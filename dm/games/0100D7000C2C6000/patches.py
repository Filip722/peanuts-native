# Unity 2018.1.2f1's ThreadedStreamBuffer uses a store-release followed by
# a plain load on the paired position and sleeping flag. On Thor, the first
# stage stalled with the reader and its publisher both asleep (the waits were
# consecutive, main+0x159e4cc on the reader). Order each proven pair with LDAR.
# See docs/reference/threads.md, "Unity's stream buffer handshake".
CUTS = {
    'b528b17ad9c71f4186a02a34622397b7': [
        (0x14ab214, '080140b9', '08fddf88', 'read reader-sleep flag after publishing write position'),
        (0x14c1464, '080140b9', '08fddf88', 'read writer-sleep flag after publishing read position'),
        (0x159de0c, '080140b9', '08fddf88', 'read writer-sleep flag after publishing read position'),
        (0x159df04, '080140b9', '08fddf88', 'read writer-sleep flag after publishing read position'),
        (0x159e140, '080140b9', '08fddf88', 'read reader-sleep flag after publishing write position'),
        (0x159e234, '080140b9', '08fddf88', 'read reader-sleep flag after publishing write position'),
        (0x159e438, '080140b9', '08fddf88', 'reload write position after marking the reader asleep'),
        (0x159e770, '290140b9', '29fddf88', 'reload read position after marking the writer asleep'),
    ],
}

BINDING = [
    {'what': 'ThreadedStreamBuffer load-acquires', 'now': 'build', 'goal': 'engine', 'purpose': 'race',
     'why': 'Unity 2018.1 publishes a position or sleeping flag and must order the read of its partner after that store.',
     'blocked': 'Only these eight sites in this exact build were checked, so do not match unverified builds.'},
]
