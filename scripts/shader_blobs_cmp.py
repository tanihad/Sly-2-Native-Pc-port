"""(hdr) Compare the compiled shader blobs of two build/gen/gpu_shaders.h files by name: every shader of the first must
be byte-identical in the second (new shaders in the second are listed). Proves that a change to shared shader sources
left the existing permutations' DXBC untouched.
    python scripts/shader_blobs_cmp.py <old gpu_shaders.h> <new gpu_shaders.h>
Exit 0: all of old's shaders identical in new."""
import re
import sys


def blobs(path):
    text = open(path, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r"static const unsigned char gpu_sh_(\w+)\[(\d+)\] = \{([^}]*)\}", text):
        out[m.group(1)] = bytes(int(x) for x in m.group(3).replace("\n", " ").split(",") if x.strip())
    return out


def main():
    a, b = blobs(sys.argv[1]), blobs(sys.argv[2])
    diff = [n for n in a if n not in b or a[n] != b[n]]
    new = [n for n in b if n not in a]
    print(f"{len(a)} shaders before, {len(b)} after: {len(a) - len(diff)} identical, {len(diff)} differ or missing"
          f"{': ' + ', '.join(diff) if diff else ''}; new: {', '.join(new) if new else 'none'}")
    sys.exit(1 if diff else 0)


if __name__ == "__main__":
    main()
