#!/usr/bin/env python3
"""Opt-in real provider end-to-end smoke test for pi-cpp.

Runs a minimal one-shot prompt against every provider whose API key (and any
required endpoint env) is configured. Providers without credentials are skipped
so the script is safe to run in CI and locally without real accounts. With
--dry-run, every selected provider is reported as would-run without requiring
credentials or making network requests.

Environment:
  PI_E2E_PROVIDERS=openai,anthropic   restrict providers (default: all)
  PI_E2E_MODEL_<PROVIDER>=<model>     override model for one provider
  PI_E2E_TIMEOUT=60                   per-provider timeout in seconds
  PI_E2E_MARKER=PI_CPP_E2E_OK         expected marker in the assistant reply
  PI_CODING_AGENT_DIR=/path/to/agent  optional existing agent dir for OAuth auth.json

Usage:
  python3 scripts/real_provider_e2e.py --binary ./build/pi-cpp [--json-out file]
  python3 scripts/real_provider_e2e.py --binary ./build/pi-cpp --agent-dir /path/to/agent
  python3 scripts/real_provider_e2e.py --binary ./build/pi-cpp --dry-run
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field


@dataclass
class ProviderSpec:
    name: str
    key_envs: list[str]
    default_model: str
    extra_env: list[str] = field(default_factory=list)
    required_envs: list[str] = field(default_factory=list)


PROVIDERS: list[ProviderSpec] = [
    ProviderSpec("openai", ["OPENAI_API_KEY"], "gpt-4.1-mini"),
    ProviderSpec("anthropic", ["ANTHROPIC_API_KEY"], "claude-haiku-4-5"),
    ProviderSpec("google", ["GEMINI_API_KEY", "GOOGLE_API_KEY"], "gemini-2.5-flash"),
    ProviderSpec("openrouter", ["OPENROUTER_API_KEY"], "openai/gpt-4.1-mini"),
    ProviderSpec("mistral", ["MISTRAL_API_KEY"], "mistral-medium-latest"),
    ProviderSpec("groq", ["GROQ_API_KEY"], "openai/gpt-oss-120b"),
    ProviderSpec("deepseek", ["DEEPSEEK_API_KEY"], "deepseek-v4-pro"),
    ProviderSpec("xai", ["XAI_API_KEY"], "grok-4.7"),
    ProviderSpec("cerebras", ["CEREBRAS_API_KEY"], "gpt-oss-120b"),
    ProviderSpec(
        "azure",
        ["AZURE_OPENAI_API_KEY", "AZURE_OPENAI_AD_TOKEN", "AZURE_ACCESS_TOKEN"],
        "gpt-4o",
        required_envs=["AZURE_OPENAI_BASE_URL"],
    ),
    ProviderSpec("openai-codex", [], "gpt-6.2-sol"),  # OAuth-only; uses existing auth.json
    ProviderSpec("google-ai-ultra", [], "gemini-helium"),  # OAuth-only
    ProviderSpec("github-copilot", ["COPILOT_GITHUB_TOKEN"], "gpt-6.1-sol"),
]


def find_key(spec: ProviderSpec, env: dict[str, str]) -> str | None:
    for name in spec.key_envs:
        if env.get(name):
            return name
    return None


def run_provider(binary: str, spec: ProviderSpec, model: str, timeout: float,
                 marker: str, agent_dir: str, cwd: str, env: dict[str, str]) -> dict:
    prompt = f"Reply with exactly {marker} and nothing else."
    started = time.time()
    try:
        completed = subprocess.run(
            [
                binary,
                "--print",
                "--no-session",
                "--no-extensions",
                "--no-mcp",
                "--no-skills",
                "--no-prompt-templates",
                "--provider",
                spec.name,
                "--model",
                model,
                "--agent-dir",
                agent_dir,
                "--cwd",
                cwd,
                prompt,
            ],
            capture_output=True,
            text=True,
            timeout=timeout,
            env=env,
        )
        elapsed = time.time() - started
        stdout = completed.stdout.strip()
        ok = completed.returncode == 0 and marker in stdout
        return {
            "provider": spec.name,
            "model": model,
            "status": "passed" if ok else "failed",
            "returncode": completed.returncode,
            "elapsedSeconds": round(elapsed, 2),
            "markerFound": marker in stdout,
            "stdoutTail": stdout[-500:],
            "stderrTail": completed.stderr.strip()[-1000:],
        }
    except subprocess.TimeoutExpired as exc:
        return {
            "provider": spec.name,
            "model": model,
            "status": "timeout",
            "returncode": None,
            "elapsedSeconds": round(time.time() - started, 2),
            "markerFound": False,
            "stdoutTail": (exc.stdout or "")[-500:] if isinstance(exc.stdout, str) else "",
            "stderrTail": (exc.stderr or "")[-1000:] if isinstance(exc.stderr, str) else "",
        }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./build/pi-cpp")
    parser.add_argument("--providers", default=os.environ.get("PI_E2E_PROVIDERS", ""))
    parser.add_argument("--timeout", type=float, default=float(os.environ.get("PI_E2E_TIMEOUT", "60")))
    parser.add_argument("--marker", default=os.environ.get("PI_E2E_MARKER", "PI_CPP_E2E_OK"))
    parser.add_argument("--json-out", default="")
    parser.add_argument("--agent-dir", default=os.environ.get("PI_CODING_AGENT_DIR", ""),
                        help="existing agent dir containing auth.json for OAuth-only providers")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()

    binary = os.path.abspath(args.binary)
    if not os.path.exists(binary):
        print(f"error: binary not found: {binary}", file=sys.stderr)
        return 2
    source_agent = os.path.abspath(args.agent_dir) if args.agent_dir else ""
    if source_agent and not os.path.isdir(source_agent):
        print(f"error: agent dir not found: {source_agent}", file=sys.stderr)
        return 2
    auth_store_available = bool(source_agent and os.path.exists(os.path.join(source_agent, "auth.json")))
    selected = {p.strip() for p in args.providers.split(",") if p.strip()}
    env = dict(os.environ)
    temp = tempfile.mkdtemp(prefix="pi-cpp-real-e2e-")
    agent_dir = os.path.join(temp, "agent")
    cwd = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(cwd)

    results: list[dict] = []
    try:
        for spec in PROVIDERS:
            if selected and spec.name not in selected:
                continue
            model_env = env.get(f"PI_E2E_MODEL_{spec.name.upper().replace('-', '_')}")
            model = model_env or spec.default_model
            key_env = find_key(spec, env)
            if args.dry_run:
                results.append({
                    "provider": spec.name,
                    "model": model,
                    "status": "would-run",
                    "authMode": "api-key" if spec.key_envs else "oauth",
                    "credentialEnv": key_env,
                    "credentialConfigured": (key_env is not None) if spec.key_envs else None,
                    "authStoreAvailable": auth_store_available if not spec.key_envs else None,
                    "requiredEnv": list(spec.required_envs),
                    "missingRequiredEnv": [name for name in spec.required_envs if not env.get(name)],
                })
                continue
            if spec.key_envs and key_env is None:
                results.append({"provider": spec.name, "status": "skipped",
                                "reason": "missing " + "/".join(spec.key_envs)})
                continue
            missing = [name for name in spec.required_envs if not env.get(name)]
            if missing:
                results.append({"provider": spec.name, "status": "skipped",
                                "reason": "missing " + "/".join(missing)})
                continue
            if not spec.key_envs and not os.path.exists(os.path.join(agent_dir, "auth.json")):
                # OAuth-only providers can only run when the caller provides a
                # pre-authenticated agent dir via --agent-dir / PI_CODING_AGENT_DIR.
                if auth_store_available:
                    shutil.copyfile(os.path.join(source_agent, "auth.json"),
                                    os.path.join(agent_dir, "auth.json"))
                else:
                    results.append({"provider": spec.name, "status": "skipped",
                                    "reason": "OAuth credential store not provided (use --agent-dir)"})
                    continue
            results.append(run_provider(binary, spec, model, args.timeout, args.marker,
                                        agent_dir, cwd, env))
    finally:
        shutil.rmtree(temp, ignore_errors=True)

    summary = {
        "generatedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "binary": binary,
        "results": results,
        "dryRun": args.dry_run,
        "passed": sum(1 for r in results if r.get("status") == "passed"),
        "failed": sum(1 for r in results if r.get("status") in ("failed", "timeout")),
        "skipped": sum(1 for r in results if r.get("status") == "skipped"),
        "wouldRun": sum(1 for r in results if r.get("status") == "would-run"),
    }
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as handle:
            json.dump(summary, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
    for item in results:
        status = item.get("status", "unknown")
        detail = item.get("reason") or item.get("stderrTail") or item.get("stdoutTail") or ""
        print(f"{status.upper():8} {item.get('provider')} {item.get('model', '')} {detail[:200]}")
    print(f"real provider e2e: passed={summary['passed']} failed={summary['failed']} "
          f"skipped={summary['skipped']} would_run={summary['wouldRun']}")
    return 1 if summary["failed"] > 0 else 0


if __name__ == "__main__":
    raise SystemExit(main())
