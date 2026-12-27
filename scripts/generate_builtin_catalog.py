#!/usr/bin/env python3
"""Generate src/runtime/src/builtin_catalog_data.inc from pi-ai's built-in model data.

Usage: generate_builtin_catalog.py [<pi-ai dist>/providers/data]

The script reads the JSON model data shipped by @earendil-works/pi-ai 1.11.0
(models.dev snapshot) without modifying the reference tree.
"""
from __future__ import annotations

import json
import os
import sys

DEFAULT_DATA = (
    "/home/sinan/.app/node/lib/node_modules/@earendil-works/pi-coding-agent/"
    "node_modules/@earendil-works/pi-ai/dist/providers/data"
)

PROVIDER_META = {
    "amazon-bedrock": ("Amazon Bedrock", "https://bedrock-runtime.us-east-1.amazonaws.com"),
    "ant-ling": ("Ant Ling", "https://api.ant-ling.com/v1"),
    "anthropic": ("Anthropic", "https://api.anthropic.com"),
    "azure": ("Azure", ""),
    "baseten": ("Baseten", "https://inference.baseten.co/v1"),
    "cerebras": ("Cerebras", "https://api.cerebras.ai/v1"),
    "cloudflare-ai-gateway": ("Cloudflare AI Gateway", ""),
    "cloudflare-workers-ai": ("Cloudflare Workers AI", ""),
    "deepseek": ("DeepSeek", "https://api.deepseek.com"),
    "fireworks": ("Fireworks", "https://api.fireworks.ai/inference"),
    "github-copilot": ("GitHub Copilot", "https://api.individual.githubcopilot.com"),
    "google": ("Google", "https://generativelanguage.googleapis.com/v1beta"),
    "google-ai-ultra": ("Google AI Ultra plan", "https://generativelanguage.googleapis.com/v1beta"),
    "google-vertex": ("Google Vertex AI", ""),
    "groq": ("Groq", "https://api.groq.com/openai/v1"),
    "huggingface": ("Hugging Face", "https://router.huggingface.co/v1"),
    "kimi-coding": ("Kimi For Coding", "https://api.kimi.com/coding/v1"),
    "meta": ("Meta", "https://api.meta.ai/v1"),
    "minimax": ("MiniMax", "https://api.minimax.io/anthropic"),
    "minimax-cn": ("MiniMax CN", "https://api.minimaxi.com/anthropic"),
    "mistral": ("Mistral", "https://api.mistral.ai"),
    "moonshotai": ("Moonshot AI", "https://api.moonshot.ai/v1"),
    "moonshotai-cn": ("Moonshot AI CN", "https://api.moonshot.cn/v1"),
    "nvidia": ("NVIDIA", "https://integrate.api.nvidia.com/v1"),
    "openai": ("OpenAI", "https://api.openai.com/v1"),
    "openai-codex": ("OpenAI Codex", "https://chatgpt.com/backend-api"),
    "opencode": ("OpenCode Zen", ""),
    "opencode-go": ("OpenCode Go", ""),
    "openrouter": ("OpenRouter", "https://openrouter.ai/api/v1"),
    "qwen-token-plan": ("Qwen Token Plan Team", "https://token-plan.maas.qwencloudapi.com/compatible-mode/v1"),
    "qwen-token-plan-cn": ("Qwen Token Plan Team CN", "https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1"),
    "qwen-token-plan-individual": ("Qwen Token Plan Individual", "https://token-plan.maas.qwencloudapi.com/compatible-mode/v1"),
    "qwen-token-plan-individual-cn": ("Qwen Token Plan Individual CN", "https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1"),
    "radius": ("Radius", ""),
    "together": ("Together", "https://api.together.ai/v1"),
    "typesafe": ("TypeSafe", ""),
    "vercel-ai-gateway": ("Vercel AI Gateway", "https://ai-gateway.vercel.sh"),
    "xai": ("xAI", "https://api.x.ai/v1"),
    "xiaomi": ("Xiaomi", "https://api.xiaomimimo.com/v1"),
    "xiaomi-token-plan-ams": ("Xiaomi Token Plan AMS", "https://token-plan-ams.xiaomimimo.com/v1"),
    "xiaomi-token-plan-cn": ("Xiaomi Token Plan CN", "https://token-plan-cn.xiaomimimo.com/v1"),
    "xiaomi-token-plan-sgp": ("Xiaomi Token Plan SGP", "https://token-plan-sgp.xiaomimimo.com/v1"),
    "zai": ("Z.AI", "https://api.z.ai/api/coding/paas/v4"),
    "zai-coding-cn": ("Z.AI Coding CN", "https://open.bigmodel.cn/api/coding/paas/v4"),
}

DEFAULT_MODEL = {
    "amazon-bedrock": "us.anthropic.claude-opus-5-5",
    "ant-ling": "Ling-3.1-flash",
    "anthropic": "claude-opus-5-5",
    "openai": "gpt-6.2-sol",
    "azure": "gpt-6.2-sol",
    "openai-codex": "gpt-6.2-sol",
    "radius": "deepseek-v4.1-flash",
    "nvidia": "nvidia/nemotron-3.5-super-vl-120b-a12b",
    "deepseek": "deepseek-v4-pro",
    "google": "gemini-4-argon",
    "google-vertex": "gemini-4-argon",
    "google-ai-ultra": "gemini-helium",
    "github-copilot": "gpt-6.1-sol",
    "openrouter": "moonshotai/kimi-k2.7-code",
    "vercel-ai-gateway": "zai/glm-5.3",
    "xai": "grok-4.7",
    "groq": "openai/gpt-oss-120b",
    "cerebras": "gpt-oss-120b",
    "zai": "glm-5.3",
    "zai-coding-cn": "glm-5.3",
    "mistral": "mistral-medium-latest",
    "minimax": "MiniMax-M3",
    "minimax-cn": "MiniMax-M3",
    "moonshotai": "kimi-k2.7-code",
    "moonshotai-cn": "kimi-k2.7-code",
    "huggingface": "moonshotai/Kimi-K2.7-Code",
    "fireworks": "accounts/fireworks/models/kimi-k3",
    "together": "moonshotai/Kimi-K3",
    "baseten": "zai-org/GLM-5.3",
    "opencode": "kimi-k3.1-pro",
    "opencode-go": "kimi-k3.1-pro",
    "kimi-coding": "kimi-for-coding",
    "meta": "muse-spark-1.3",
    "cloudflare-workers-ai": "@cf/zai-org/glm-5.3",
    "cloudflare-ai-gateway": "workers-ai/@cf/zai-org/glm-5.3",
    "qwen-token-plan": "qwen3.8-max",
    "qwen-token-plan-cn": "qwen3.8-max",
    "qwen-token-plan-individual": "qwen3.8-max",
    "qwen-token-plan-individual-cn": "qwen3.8-max",
    "xiaomi": "mimo-v2.6-pro",
    "xiaomi-token-plan-cn": "mimo-v2.6-pro",
    "xiaomi-token-plan-ams": "mimo-v2.6-pro",
    "xiaomi-token-plan-sgp": "mimo-v2.6-pro",
}


def main() -> int:
    data_dir = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DATA
    manifest = json.load(open(os.path.join(data_dir, ".manifest.json"), encoding="utf-8"))
    generated_at = manifest.get("generatedAt", "")
    providers = {}
    for name in sorted(os.listdir(data_dir)):
        if not name.endswith(".json") or name.startswith("."):
            continue
        pid = name[:-5]
        raw = json.load(open(os.path.join(data_dir, name), encoding="utf-8"))
        models = []
        seen = set()
        for api in raw.values():
            if not isinstance(api, dict):
                continue
            for model in api.values():
                if not isinstance(model, dict) or "id" not in model:
                    continue
                entry = dict(model)
                entry["provider"] = pid
                key = (entry.get("type", "chat"), entry["id"])
                if key in seen:
                    continue
                seen.add(key)
                models.append(entry)
        meta = PROVIDER_META.get(pid, (pid, ""))
        providers[pid] = {
            "name": meta[0],
            "baseUrl": meta[1],
            "defaultModel": DEFAULT_MODEL.get(pid, ""),
            "models": models,
        }
    payload = {"generatedAt": generated_at, "providers": providers}
    text = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
    out_path = os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
        "src", "runtime", "src", "builtin_catalog_data.inc",
    )
    with open(out_path, "w", encoding="utf-8") as handle:
        handle.write("// Generated by scripts/generate_builtin_catalog.py from pi-ai 1.11.0 model data.\n")
        handle.write("// Do not edit manually.\n")
        handle.write('static const char kBuiltinCatalogJson[] = R"PI_CATALOG(')
        handle.write(text)
        handle.write(')PI_CATALOG";\n')
    print(f"wrote {out_path}: {len(providers)} providers, {sum(len(v['models']) for v in providers.values())} models, {len(text)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
