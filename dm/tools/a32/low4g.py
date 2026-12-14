"""Free address ranges below 4 GB in a process's /proc/<pid>/maps: where a 32-bit guest can be identity-mapped.
python3 -m a32.low4g < maps   prints the gaps, largest first. The floor is Linux's usual mmap_min_addr (64 KB)."""
import sys

FLOOR, TOP = 0x10000, 1 << 32


def free_gaps(maps_text):
    """[(start, end)] free below 4 GB, largest first (equal sizes: lower address first)"""
    spans = []
    for line in maps_text.splitlines():
        if not line.strip(): continue
        lo, hi = (int(x, 16) for x in line.split()[0].split('-'))
        if lo < TOP: spans.append((max(lo, FLOOR), min(hi, TOP)))
    gaps, at = [], FLOOR
    for lo, hi in sorted(spans):
        if lo > at: gaps.append((at, lo))
        at = max(at, hi)
    if at < TOP: gaps.append((at, TOP))
    return sorted(gaps, key=lambda g: (-(g[1] - g[0]), g[0]))


if __name__ == '__main__':
    for lo, hi in free_gaps(sys.stdin.read())[:8]: print(f'{lo:#010x}-{hi:#011x}\t{(hi - lo) >> 20} MB')
