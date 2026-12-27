#!/usr/bin/env python3
# decode_fastcon.py — invert protocol.cpp's FastCon encode pipeline (full decoder).
#
# Air frame (captured after the "F0 FF" company prefix) = LFSR-whitened RF frame
# with the first 15 preamble bytes already stripped. Inverse: prepend the 15
# preamble bytes, de-whiten (LFSR seed 0x25), read the 16-byte body at RF offset
# 0x15 (== byte 6 of the 24-byte payload, after the 0x71 0x0F 0x55 C1 C2 C3 prefix).
#
#   body[0:4]  = header, XORed with the FACTORY key (5E 36 7B C4)  -- NEVER the mesh key
#   body[4:16] = 12-byte data, XORed with the 4-byte MESH key (repeating)
#
# The header needs NO key -> type/seq/safekey/checksum are always readable.
# The data region needs the mesh key. We either take it via --key, or auto-recover
# it from a batch: on an 8-byte command body[12:16] is zero-padding XOR key = the
# raw 4-byte mesh key, so its mode across frames is the key. The command length is
# found by the build_body checksum (protocol.cpp:100):
#   body_cksum == (p[0]+p[1]+p[2] + sum(plaintext_data[:len])) & 0xFF
#
# Confirmed on capture_20261118_174310.log: header XORs with FACTORY even on
# CONTROL (checksum closes 267 frames under FACTORY, 0 under the mesh key); the
# recovered mesh key is 36 38 37 39; command opcodes seen: 0x21 assign,
# 0x22 single on/off, 0x43/0x93 group (2A A8 prefix), 0x72 single color.
#
# usage:
#   decode_fastcon.py 6d b6 43 ...             # one captured payload (after F0 FF)
#   decode_fastcon.py --key 36383739 6d ...    # one payload + explicit mesh key
#   decode_fastcon.py --file cap.txt           # batch: auto-recover key, distinct payloads
#   decode_fastcon.py --relay cap.txt          # per-frame table + fwd/seq summaries +
#                                              # relay-pair hunt (same type/i2/seq seen
#                                              # with a flipped forward bit or 2 checksums)
import sys
import re
from collections import Counter, defaultdict

FACTORY = [0x5e, 0x36, 0x7b, 0xc4]  # protocol::DEFAULT_KEY
SEED = 0x25
PREAMBLE = 15                        # bytes stripped by generate_command
NAMES = {0: "WAKE", 2: "SET_KEY", 5: "CONTROL"}


def de_whiten(payload, preamble=PREAMBLE, seed=SEED):
    full = [0] * preamble + list(payload)
    # ctx init (whitening_init)
    ctx = [1, (seed >> 5) & 1, (seed >> 4) & 1, (seed >> 3) & 1,
           (seed >> 2) & 1, (seed >> 1) & 1, seed & 1]
    out = []
    for b in full:
        ctx0, ctx1, ctx2, ctx3, ctx4, ctx5, ctx6 = ctx
        ctx52 = ctx5 ^ ctx2
        ctx41 = ctx4 ^ ctx1
        ctx63 = ctx6 ^ ctx3
        ctx630 = ctx63 ^ ctx0
        c = ((b & 0x80) ^ ((ctx52 ^ ctx6) << 7)) \
          + ((b & 0x40) ^ (ctx630 << 6)) \
          + ((b & 0x20) ^ (ctx41 << 5)) \
          + ((b & 0x10) ^ (ctx52 << 4)) \
          + ((b & 0x08) ^ (ctx63 << 3)) \
          + ((b & 0x04) ^ (ctx4 << 2)) \
          + ((b & 0x02) ^ (ctx5 << 1)) \
          + ((b & 0x01) ^ (ctx6 << 0))
        out.append(c & 0xff)
        # ctx update (same order as whitening_encode)
        ctx = [ctx52 ^ ctx6, ctx630, ctx41, ctx52,
               ctx52 ^ ctx3, ctx630 ^ ctx4, ctx41 ^ ctx5]
    return out


def body_at(rf, off=0x15):
    return rf[off:off + 16]


def full_body(payload):
    """16-byte body, or None if the frame is too short to hold one (truncated capture)."""
    rf = de_whiten(payload, PREAMBLE)
    if len(rf) < 0x15 + 16:
        return None
    return body_at(rf)


def hexs(bs):
    return " ".join("%02x" % b for b in bs)


def header(body):
    # header XORed with factory key (never the mesh key -- see module docstring)
    p = [body[i] ^ FACTORY[i & 3] for i in range(4)]
    b0 = p[0]
    typ = (b0 >> 4) & 0x7
    return {
        "type": typ, "type_name": NAMES.get(typ, "?"),
        "forward": bool(b0 & 0x80), "i2": b0 & 0x0f,
        "seq": p[1], "safe_key": p[2], "checksum": p[3],
    }


def plaintext_data(body, key):
    return [body[4 + j] ^ key[j & 3] for j in range(12)]


def cmd_len(pt_head, data):
    """Command length that closes the build_body checksum, else None."""
    for ln in range(1, 13):
        if (pt_head[0] + pt_head[1] + pt_head[2] + sum(data[:ln])) & 0xFF == pt_head[3]:
            return ln
    return None


def _colour_tail(data, base):
    """Decode the shared colour payload that follows an on/brightness byte.

    The byte at `base` is on(bit7)|brightness(low 7), then the light colour:
    either RGB (B R G with WW=CW=0) or white-channel (B R G=0 with WW CW set).
    Mirrors applyLight()'s d[2..7] layout for single (base=2) and group (base=4)."""
    if len(data) <= base:
        return ""
    on = bool(data[base] & 0x80)
    brt = data[base] & 0x7F
    if len(data) <= base + 6:
        return " on=%d brt=%d" % (on, brt)
    b, r, g, ww, cw = data[base + 1], data[base + 2], data[base + 3], data[base + 4], data[base + 5]
    mode = "rgb" if (b or r or g) else "ct"
    tail = " B=%02x R=%02x G=%02x" % (b, r, g)
    if mode == "ct":
        cool = cw
        k = 2700 + cool * 3300 // 255
        tail += " WW=%02x CW=%02x (~%dK)" % (ww, cw, k)
    else:
        tail += " WW=%02x CW=%02x" % (ww, cw)
    return " on=%d brt=%d %s%s" % (on, brt, mode, tail)


def classify(typ, ln, data):
    if typ == 0:
        return "WAKE (boot / keying trigger)"
    if typ == 2:
        return "SET_KEY (write mesh key onto a factory bulb)"
    if typ != 5:
        return "control (unknown type)"
    op = data[0]
    if op == 0x21:  # ASSIGN / UNASSIGN:  21 <light> <group>   (group 0 = unassign)
        light = data[1] if ln > 1 else 0
        gid = data[2] if ln > 2 else 0
        verb = "UNASSIGN" if gid == 0 else "ASSIGN"
        return "%s  light=%02x -> group=%02x" % (verb, light, gid)
    if op == 0x43:  # GROUP on/off:  43 2A A8 <group> [on|brt]
        gid = data[3] if ln > 3 else 0
        state = (" ON" if (ln > 4 and data[4] & 0x80) else " OFF") if ln > 4 else ""
        extra = _colour_tail(data, 4) if ln > 4 else ""
        return "GROUP on/off  group=%02x%s%s" % (gid, state, extra)
    if op == 0x93:  # GROUP colour:  93 2A A8 <group> <on|brt> <B R G WW CW>
        gid = data[3] if ln > 3 else 0
        return "GROUP colour  group=%02x%s" % (gid, _colour_tail(data, 4))
    if (op & 0xF) == 0x03:  # other group opcodes (defensive)
        gid = data[3] if ln > 3 else 0
        return "GROUP 0x%02x  group=%02x payload=%s" % (op, gid, hexs(data[4:]))
    if (op & 0xF) == 0x0C:
        return "EFFECTS len=%d" % ln
    if op == 0x72:  # SINGLE colour:  72 <light> <on|brt> <B R G WW CW>
        light = data[1] if ln > 1 else 0
        return "SINGLE colour  light=%02x%s" % (light, _colour_tail(data, 2))
    if op == 0x22:  # SINGLE on/off:  22 <light> <on|brt>
        light = data[1] if ln > 1 else 0
        state = "ON" if (ln > 2 and data[2] & 0x80) else "OFF"
        brt = (" brt=%d" % (data[2] & 0x7F)) if ln > 2 else ""
        return "SINGLE on/off  light=%02x %s%s" % (light, state, brt)
    return "control opcode=0x%02x len=%d" % (op, ln)


def recover_key(bodies):
    """Recover the mesh key from a batch of bodies.

    On a command whose data region is zero-padded in its last 4 bytes (a short
    command, e.g. the 3-byte ASSIGN) body[12:16] == the raw 4-byte key. But a
    capture dominated by long (12-byte) colour frames has NON-zero tails, so the
    naive mode of body[12:16] picks up the wrong bytes. Instead: take every
    distinct tail as a candidate key and keep the one under which the MOST frames
    close their build_body checksum (cmd_len != None) — that's the real key."""
    tails = [tuple(b[12:16]) for b in bodies]
    if not tails:
        return None
    def closes(key):
        k = list(key)
        n = 0
        for b in bodies:
            data = plaintext_data(list(b), k)
            pt_head = [b[i] ^ FACTORY[i & 3] for i in range(4)]
            if cmd_len(pt_head, data) is not None:
                n += 1
        return n
    best, best_n = None, -1
    for cand in sorted(set(tails)):
        c = closes(cand)
        if c > best_n:
            best, best_n = cand, c
    return list(best) if best is not None else None


def decode_with_any_key(body, cands):
    """Decode one body under whichever candidate key closes its checksum.

    A capture often mixes senders (our board's key + the app's key), so no single
    key decodes every frame. For each candidate key we check the build_body
    checksum; the one that closes wins, preferring the LONGEST valid length (a
    real command beats a spurious short prefix-closure). Returns (key, ln, data)
    or None if no candidate closes it."""
    pt = [body[i] ^ FACTORY[i & 3] for i in range(4)]
    best = None
    for k in cands:
        data = plaintext_data(list(body), k)
        ln = cmd_len(pt, data)
        if ln is None:
            continue
        if best is None or ln > best[1]:
            best = (k, ln, data)
    return best


def decode(payload, key=None, preamble=PREAMBLE, quiet=False):
    rf = de_whiten(payload, preamble)
    if len(rf) < 0x15 + 16:
        return "  (frame too short: %d bytes after de-whiten; expected >= %d)" % (len(rf), 0x15 + 16)
    body = body_at(rf)
    h = header(body)
    if not quiet:
        print("  body@0x15 (%d b): %s" % (len(body), hexs(body)))
        print("  header: type=%d %s  fwd=%d i2=%d seq=0x%02x safekey=0x%02x cksum=0x%02x"
              % (h["type"], h["type_name"], h["forward"], h["i2"],
                 h["seq"], h["safe_key"], h["checksum"]))
    if key is None:
        if not quiet:
            print("  data (raw, mesh key unknown -- pass --key or use --file to auto-recover): %s" % hexs(body[4:]))
        return h
    data = plaintext_data(body, key)
    pt_head = [body[i] ^ FACTORY[i & 3] for i in range(4)]
    ln = cmd_len(pt_head, data)
    if not quiet:
        if ln is None:
            # WAKE/SET_KEY use the factory key for the data region, not the mesh key
            print("  data (len not checksum-valid with mesh key -> WAKE/SET_KEY; raw): %s" % hexs(data))
        else:
            print("  data (len=%d): %s" % (ln, hexs(data[:ln])))
            print("  command: %s" % classify(h["type"], ln, data[:ln]))
    return h


def parse_log(path):
    """Return [(ts, mac, payload)] for every FastCon (F0 FF) frame in a capture log.

    ts/mac come from the staged_capture line shape
    `[HH:MM:SS.mmm] t=NNNs RAW <mac> mfg(N): <hex>`; each is "" when a line
    lacks that prefix, so this still works on a bare `mfg(N): <hex>` dump."""
    ts_rx = re.compile(r"\[([^\]]*)\]")
    mac_rx = re.compile(r"RAW ([0-9a-f:]{17})")
    out = []
    for line in open(path).read().splitlines():
        if "mfg(" not in line:
            continue
        b = [int(x, 16) for x in line.split("mfg(", 1)[1].split("):", 1)[1].split()]
        if len(b) < 2 or b[0] != 0xF0 or b[1] != 0xFF:
            continue
        ts = ts_rx.search(line)
        mac = mac_rx.search(line)
        out.append((ts.group(1) if ts else "", mac.group(1) if mac else "", b[2:]))
    return out


def decode_frame(payload, key=None):
    """One payload -> (body, header, data, ln), or None if the frame is truncated."""
    body = full_body(payload)
    if body is None:
        return None
    h = header(list(body))
    data = plaintext_data(list(body), key) if key else None
    pt_head = [body[i] ^ FACTORY[i & 3] for i in range(4)]
    ln = cmd_len(pt_head, data) if data is not None else None
    return body, h, data, ln


def relay_analysis(path, key=None):
    """Per-frame table + forward/seq summaries + the relay-pair hunt.

    The hunt is the point of the mesh-relay question: the SAME (type, i2, seq)
    seen with >1 forward bit, or the same command body seen with 2 different
    checksums, is direct evidence that bulbs re-broadcast (relay) a command
    rather than each originating its own — the header seq stays put while the
    checksum/forward flip per re-broadcaster (protocol.md §2.8)."""
    frames = parse_log(path)
    print("FastCon (F0 FF) frames: %d  |  distinct MACs: %d"
          % (len(frames), len(set(m for _, m, _ in frames if m))))
    bodies = [full_body(p) for _, _, p in frames]
    bodies = [b for b in bodies if b is not None]
    if key is None:
        key = recover_key(bodies) if bodies else None
    print("recovered mesh key: %s" % (hexs(key) if key else "(none)"))

    # per-frame table (condensed): time, mac, type, fwd, i2, seq, cksum, command
    print("\n%-13s %-18s %-6s %-3s %-3s %-5s %-6s  %s"
          % ("time", "mac", "type", "fwd", "i2", "seq", "cksum", "command"))
    decoded = []
    for ts, mac, p in frames:
        d = decode_frame(p, key)
        if d is None:
            continue
        _, h, data, ln = d
        cmd = classify(h["type"], ln, data[:ln]) if (ln is not None and key) else ""
        decoded.append((ts, mac, h))
        print("%-13s %-18s %-6s %-3d %-3d %-5s %-6s  %s"
              % (ts, mac, h["type_name"], h["forward"], h["i2"],
                 "0x%02x" % h["seq"], "0x%02x" % h["checksum"], cmd))

    # summaries
    print("\nBy (type, fwd):")
    g = Counter((h["type_name"], h["forward"]) for _, _, h in decoded)
    for (ty, fwd), v in sorted(g.items()):
        print("  %-8s fwd=%d : %d" % (ty, fwd, v))

    print("\nBy (type, i2, fwd):")
    g2 = Counter((h["type_name"], h["i2"], h["forward"]) for _, _, h in decoded)
    for (ty, i2, fwd), v in sorted(g2.items()):
        print("  %-8s i2=%d fwd=%d : %d" % (ty, i2, fwd, v))

    # relay-pair hunt: same (type, i2, seq) with >1 distinct forward bit or checksum
    print("\nRelay-pair hunt — (type,i2,seq) with >1 fwd or >1 checksum:")
    byseq = defaultdict(lambda: {"fwd": set(), "cksum": set(), "mac": set()})
    for ts, mac, h in decoded:
        e = byseq[(h["type_name"], h["i2"], h["seq"])]
        e["fwd"].add(h["forward"])
        e["cksum"].add(h["checksum"])
        e["mac"].add(mac)
    found = 0
    for k, e in sorted(byseq.items()):
        if len(e["fwd"]) > 1 or len(e["cksum"]) > 1:
            found += 1
            print("  %-8s i2=%d seq=0x%02x  fwd=%s  cksum=%s  macs=%d"
                  % (k[0], k[1], k[2], sorted(e["fwd"]),
                     ["0x%02x" % c for c in sorted(e["cksum"])], len(e["mac"])))
    if not found:
        print("  (none — no same-seq fwd flip or checksum mutation seen)")


def main():
    args = sys.argv[1:]
    key = None
    if args and args[0] == "--key":
        key = [int(args[1][i:i + 2], 16) for i in range(0, 8, 2)]
        args = args[2:]
    if args and args[0] == "--relay":
        relay_analysis(args[1], key=key)
        return
    if args and args[0] == "--file":
        frames = [p for _, _, p in parse_log(args[1])]
        if not frames:
            print("  (no F0 FF frames in %s)" % args[1])
            return
        bodies = [full_body(p) for p in frames]
        bodies = [b for b in bodies if b is not None]
        short = len(frames) - len(bodies)
        print("  %d F0 FF frames (%d full, %d too-short ignored)" % (len(frames), len(bodies), short))

        # A capture usually mixes senders (our board's key + the app's key), so a
        # single recovered key won't decode every frame. Collect every candidate
        # key (each frame's own tail) and let each frame resolve under whichever
        # closes its checksum — that's why mixed captures decode fully here.
        cands = [list(t) for t in sorted(set(tuple(b[12:16]) for b in bodies))]
        if key is not None:
            cands.append(key)

        agg = Counter()
        unknown = 0
        for b in bodies:
            typ = header(list(b))["type"]
            r = decode_with_any_key(b, cands)
            if r is None:
                unknown += 1
                continue
            k, ln, data = r
            khex = " ".join("%02x" % x for x in k)
            agg[(typ, khex, " ".join("%02x" % x for x in data[:ln]), ln)] += 1

        print("\n  distinct payloads (%d%s):"
              % (len(agg), ("  + %d undecoded under any candidate key" % unknown) if unknown else ""))
        for (typ, khex, dstr, ln), n in agg.most_common():
            d = [int(x, 16) for x in dstr.split()]
            print("    x%-4d key=%-12s data=%s   ->  %s" % (n, khex, dstr, classify(typ, ln, d)))
        return
    if not args:
        print("usage: decode_fastcon.py <hexbytes...> [--key aabbccdd] | --file <log> | --relay <log>")
        return
    payload = [int(x, 16) for x in args]
    print("=== payload (%d b) ===" % len(payload))
    decode(payload, key=key)


if __name__ == "__main__":
    main()
