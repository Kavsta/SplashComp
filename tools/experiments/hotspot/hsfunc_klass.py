def klass(w):
    op = w >> 26; xo = (w >> 1) & 0x3FF
    if op in (32, 33, 34, 35, 40, 41, 42, 43): return 'int load (lwz/lbz/lhz/lha +u)'
    if op in (36, 37, 38, 39, 44, 45): return 'int store (stw/stb/sth +u)'
    if op in (46, 47): return 'lmw/stmw'
    if op in (48, 49, 50, 51): return 'fp load (lfs/lfd)'
    if op in (52, 53, 54, 55): return 'fp store (stfs/stfd)'
    if op in (56, 57, 60, 61): return 'paired-single quantised load/store'
    if op == 4: return 'paired-single arithmetic'
    if op in (59, 63): return 'fp arithmetic/compare'
    if op == 16: return 'conditional branch (bc)'
    if op == 18: return 'call (bl)' if (w & 1) else 'direct branch (b)'
    if op == 19:
        if xo == 16: return 'return / bclr'
        if xo == 528: return 'indirect branch / call (bcctr)'
        return 'cr logic / other op19'
    if op in (10, 11): return 'compare (cmpi/cmpli)'
    if op == 31:
        if xo in (0, 32): return 'compare (cmp/cmpl)'
        if xo in (23, 55, 87, 119, 279, 311, 343, 375, 534, 790): return 'int load indexed'
        if xo in (151, 183, 215, 247, 407, 439, 662, 918): return 'int store indexed'
        if xo in (535, 567, 599, 631, 663, 695, 727, 759, 983): return 'fp load/store indexed'
        if xo in (339, 467, 19, 144): return 'spr/cr move (mflr/mtlr/mfcr/mtcrf)'
        if xo in (20, 150): return 'lwarx/stwcx.'
        return 'int arithmetic/logic (op31)' + (' Rc' if (w & 1) else '')
    if op in (7, 8, 12, 13, 14, 15, 20, 21, 23, 24, 25, 26, 27, 28, 29): return 'int arithmetic/logic (imm, rotate)'
    return 'other op%d' % op
