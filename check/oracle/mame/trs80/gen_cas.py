import sys


def payload(n, seed):
    return bytes(((i * 73 + seed * 29 + (i >> 3)) ^ (i * i)) & 0xFF for i in range(n))


def tape(kind):
    if kind == "1500":
        return b"\x55" * 64 + b"\x7f" + payload(48, 3)
    return b"\x00" * 32 + b"\xa5" + payload(40 if kind == "500" else 20, 1 if kind == "500" else 2)


def main():
    kind, path = sys.argv[1], sys.argv[2]
    with open(path, "wb") as f:
        f.write(tape(kind))


main()
