// Adapted from pi-rust crates/pi-js/tests/node_buffer.rs BUFFER_SCRIPT
// (subset supported by the pi-cpp QuickJS Node built-in layer).
import { Buffer } from "node:buffer";
export default function (pi) {
  pi.registerCommand("fixture", {
    description: "node compat fixture",
    async handler() {
      const out = {};
      const b = Buffer.from("héllo wörld");
      out.len = b.length;
      out.hex = b.toString("hex");
      out.b64 = Buffer.from("hello").toString("base64");
      out.b64url = Buffer.from([251, 255, 254]).toString("base64url");
      out.fromB64 = Buffer.from("aGVsbG8=", "base64").toString();
      out.latin1 = Buffer.from("ÿ", "latin1")[0];
      out.utf16 = Buffer.from("hi", "utf16le").toJSON();
      out.concat = Buffer.concat([Buffer.from("ab"), Buffer.from("cd")]).toString();
      out.slice = b.slice(0, 5).toString();
      out.isBuf = Buffer.isBuffer(b.subarray(1));
      out.indexOf = [b.indexOf("l"), b.lastIndexOf("l"), b.includes("wör"), b.indexOf(Buffer.from("zz"))];
      const n = Buffer.alloc(16);
      n.writeUInt32BE(0xdeadbeef, 0);
      n.writeInt16LE(-2, 4);
      n.writeDoubleLE(1.5, 8);
      out.nums = [n.readUInt32BE(0), n.readInt16LE(4), n.readDoubleLE(8), n.readUIntBE(0, 3), n.readIntLE(4, 2)];
      out.big = Buffer.from([1, 0, 0, 0, 0, 0, 0, 0]).readBigUInt64LE(0).toString();
      out.fill = Buffer.alloc(5, "ab").toString();
      out.compare = [Buffer.compare(Buffer.from("a"), Buffer.from("b")), Buffer.from("x").equals(Buffer.from("x"))];
      out.write = (() => { const w = Buffer.alloc(4); const c = w.write("€€", 0); return [c, w.toJSON().data]; })();
      out.byteLength = [Buffer.byteLength("€"), Buffer.byteLength("aGk=", "base64")];
      out.fromArr = Buffer.from([256, 1, -1]).toJSON().data;
      out.swap = Buffer.from([1, 2, 3, 4]).swap16().toJSON().data;
      out.enc = [Buffer.isEncoding("UTF-8"), Buffer.isEncoding("nope")];
      out.copy = (() => { const t = Buffer.alloc(4); Buffer.from("xyz").copy(t, 1); return t.toString("hex"); })();
      out.dec = new TextDecoder().decode(new Uint8Array([0xef, 0xbb, 0xbf, 0x68, 0x69]));
      out.enc2 = Array.from(new TextEncoder().encode("é"));
      out.encInto = new TextEncoder().encodeInto("a€b", new Uint8Array(3));
      const td = new TextDecoder();
      out.stream = td.decode(new Uint8Array([0xe2, 0x82]), { stream: true }) + td.decode(new Uint8Array([0xac]));
      const { StringDecoder } = await import("node:string_decoder");
      const sd = new StringDecoder("utf8");
      out.sd = [sd.write(Buffer.from([0xe2])), sd.write(Buffer.from([0x82, 0xac])), sd.end()];
      const sd64 = new StringDecoder("base64");
      out.sd64 = sd64.write(Buffer.from("ab")) + "|" + sd64.end();
      return JSON.stringify(out);
    },
  });
}
