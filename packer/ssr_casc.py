# A range of one Blizzard CASC archive (casc_jobs, casc_shaders).
# A reader of shader_split.py: shader_readers.py has the contract and the order.

MAGICS = ()
JOB = 'CASC'


def scan(ss, path, rel, head, args, found, trees):
    ss.casc_shaders(path, rel, args[2][1], found)
    return rel, ss.uniq_keys(found), ss.var_pairs(found), trees
