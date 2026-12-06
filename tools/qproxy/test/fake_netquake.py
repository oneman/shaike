#!/usr/bin/env python3
"""A stand-in NetQuake server and client for testing qproxy without the game.

The server answers a CCREQ_CONNECT the way net_dgrm.c does (CCREP_ACCEPT with
a new game port), then replays a .dem file over the datagram protocol: the
signon messages as reliable messages (split into 1024-byte fragments and
resent until acknowledged), the rest as unreliable datagrams.

The client connects, acknowledges reliable fragments, sends a reliable
"prespawn" string command and a clc_move every frame, and checks that every
packet comes from the address the protocol says it must come from.

    fake_netquake.py server --port 26000 --demo demo1.dem
    fake_netquake.py client --connect 127.0.0.1:26001 --out received.dem
    fake_netquake.py extract PAK0.PAK demo1.dem out.dem
"""
import argparse
import hashlib
import socket
import struct
import sys
import time

NETFLAG_DATA = 0x00010000
NETFLAG_ACK = 0x00020000
NETFLAG_EOM = 0x00080000
NETFLAG_UNRELIABLE = 0x00100000
NETFLAG_CTL = 0x80000000
CCREQ_CONNECT = 0x01
CCREP_ACCEPT = 0x81
MAX_FRAGMENT = 1024


def header(flags, length, seq):
    return struct.pack(">II", flags | length, seq)


def read_demo(path):
    data = open(path, "rb").read()
    pos = data.index(b"\n") + 1
    blocks = []
    while pos + 16 <= len(data):
        n, = struct.unpack_from("<i", data, pos)
        angles = data[pos + 4:pos + 16]
        blocks.append((angles, data[pos + 16:pos + 16 + n]))
        pos += 16 + n
    return data[:data.index(b"\n") + 1], blocks


def extract(pak, name, out):
    d = open(pak, "rb").read()
    ofs, ln = struct.unpack_from("<ii", d, 4)
    for i in range(ln // 64):
        n, p, l = struct.unpack_from("<56sii", d, ofs + i * 64)
        if n.split(b"\0")[0].decode().lower() == name.lower():
            open(out, "wb").write(d[p:p + l])
            return
    sys.exit(f"{name} not in {pak}")


def server(args):
    _, blocks = read_demo(args.demo)
    ctl = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    ctl.bind(("127.0.0.1", args.port))
    print(f"server: listening on {args.port}, {len(blocks)} demo blocks",
          flush=True)
    while True:
        pkt, client = ctl.recvfrom(65536)
        flags, = struct.unpack_from(">I", pkt)
        if flags & NETFLAG_CTL and pkt[4] == CCREQ_CONNECT:
            break
    assert pkt[5:11] == b"QUAKE\0" and pkt[11] == 3, pkt
    game = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    game.bind(("127.0.0.1", 0))
    port = game.getsockname()[1]
    body = bytes([CCREP_ACCEPT]) + struct.pack("<i", port)
    ctl.sendto(struct.pack(">I", NETFLAG_CTL | (4 + len(body))) + body, client)
    print(f"server: accepted {client}, game port {port}", flush=True)
    game.settimeout(0.5)
    rel_seq = unrel_seq = 0
    client_rel = 0
    got_stringcmd = []
    got_moves = 0
    sent_hash = hashlib.sha256()

    def handle(pkt, src):
        nonlocal client_rel, got_moves
        assert src == client, f"game packet from {src}, expected {client}"
        h, seq = struct.unpack_from(">II", pkt)
        if h & NETFLAG_ACK:
            return ("ack", seq)
        if h & NETFLAG_DATA:
            game.sendto(header(NETFLAG_ACK, 8, seq), client)
            if seq == client_rel:
                client_rel += 1
                if pkt[8] == 4:
                    got_stringcmd.append(pkt[9:].split(b"\0")[0].decode())
        elif h & NETFLAG_UNRELIABLE and pkt[8] == 3:
            got_moves += 1
        return None

    for angles, msg in blocks[:args.blocks or None]:
        sent_hash.update(msg)
        if msg[0] != 7:  # not a frame that starts with svc_time: reliable
            frags = [msg[i:i + MAX_FRAGMENT]
                     for i in range(0, len(msg), MAX_FRAGMENT)]
            for k, f in enumerate(frags):
                flags = NETFLAG_DATA | (NETFLAG_EOM if k == len(frags) - 1
                                        else 0)
                pkt = header(flags, 8 + len(f), rel_seq) + f
                while True:  # send until acknowledged
                    game.sendto(pkt, client)
                    try:
                        while True:
                            r = handle(*game.recvfrom(65536))
                            if r == ("ack", rel_seq):
                                break
                        break
                    except socket.timeout:
                        print("server: resending", rel_seq, flush=True)
                rel_seq += 1
        else:
            game.sendto(header(NETFLAG_UNRELIABLE, 8 + len(msg), unrel_seq)
                        + msg, client)
            unrel_seq += 1
            time.sleep(args.delay)
            game.setblocking(False)
            try:
                while True:
                    handle(*game.recvfrom(65536))
            except BlockingIOError:
                pass
            game.settimeout(0.5)
    print(f"server: sent {len(blocks)} messages sha256 "
          f"{sent_hash.hexdigest()[:16]}; client stringcmds {got_stringcmd}"
          f", client moves {got_moves}", flush=True)


def client(args):
    host, port = args.connect.split(":")
    proxy_ctl = (socket.gethostbyname(host), int(port))
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    s.settimeout(5)
    body = bytes([CCREQ_CONNECT]) + b"QUAKE\0" + bytes([3])
    s.sendto(struct.pack(">I", NETFLAG_CTL | (4 + len(body))) + body, proxy_ctl)
    pkt, src = s.recvfrom(65536)
    assert src == proxy_ctl, f"accept came from {src}, not {proxy_ctl}"
    assert pkt[4] == CCREP_ACCEPT, pkt
    game = (proxy_ctl[0], struct.unpack_from("<i", pkt, 5)[0])
    print(f"client: accepted, game address {game}", flush=True)
    s.settimeout(3)
    expect = 0
    partial = b""
    messages = []
    unrel_out = 0
    rel_out_sent = False
    wrong_src = 0
    while True:
        try:
            pkt, src = s.recvfrom(65536)
        except socket.timeout:
            break
        if src != game:
            wrong_src += 1
            continue
        h, seq = struct.unpack_from(">II", pkt)
        if h & NETFLAG_DATA:
            s.sendto(header(NETFLAG_ACK, 8, seq), game)
            if seq == expect:
                expect += 1
                partial += pkt[8:]
                if h & NETFLAG_EOM:
                    messages.append(partial)
                    partial = b""
            if not rel_out_sent:
                cmd = b"\x04prespawn\0"
                s.sendto(header(NETFLAG_DATA | NETFLAG_EOM, 8 + len(cmd), 0)
                         + cmd, game)
                rel_out_sent = True
        elif h & NETFLAG_UNRELIABLE:
            messages.append(pkt[8:])
            yaw = (unrel_out * 3) % 360
            move = struct.pack("<Bf3bhhhBB", 3, 0.0, 0, int(yaw * 256 / 360)
                               - (256 if yaw >= 180 else 0), 0,
                               200, 0, 0, 1 if unrel_out % 10 == 0 else 0, 0)
            s.sendto(header(NETFLAG_UNRELIABLE, 8 + len(move), unrel_out)
                     + move, game)
            unrel_out += 1
    h = hashlib.sha256()
    for m in messages:
        h.update(m)
    print(f"client: received {len(messages)} messages sha256 "
          f"{h.hexdigest()[:16]}, {wrong_src} from a wrong address, "
          f"sent {unrel_out} moves", flush=True)
    if args.out:
        with open(args.out, "wb") as f:
            f.write(b"-1\n")
            for m in messages:
                f.write(struct.pack("<i3f", len(m), 0, 0, 0) + m)
    return 0 if wrong_src == 0 and messages else 1


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("server")
    a.add_argument("--port", type=int, default=26000)
    a.add_argument("--demo", required=True)
    a.add_argument("--blocks", type=int, default=0)
    a.add_argument("--delay", type=float, default=0.002)
    a = sub.add_parser("client")
    a.add_argument("--connect", default="127.0.0.1:26001")
    a.add_argument("--out")
    a = sub.add_parser("extract")
    a.add_argument("pak")
    a.add_argument("name")
    a.add_argument("out")
    args = ap.parse_args()
    if args.cmd == "server":
        server(args)
    elif args.cmd == "client":
        sys.exit(client(args))
    else:
        extract(args.pak, args.name, args.out)


if __name__ == "__main__":
    main()
