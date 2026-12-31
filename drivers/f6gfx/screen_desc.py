"""Screen description of the SM8635 (display 10.1) for the graphics driver, as changes to Qualcomm's X1 driver file.
The driver knows display 9.2; ours is 10.1 with the same block layout but fewer blocks. A block that does not exist resets the phone, so every
count has to be right. Used by make_pkg.py (the package) and by the dry run (test/dryrun), so both work with the same list.
Each entry: (rva, old bytes, new bytes, why)."""
import json, struct

w = lambda *v: struct.pack('<%dI' % len(v), *v)
CLOCKS_FREE = 0x2FE730          # clock source list of display 8.0, never used here: room for ours (31 records)
CLOCKS_92 = 0x2FFDE0            # clock source list of display 9.2 (26 records of 0x58)
LIMITS = [(0x301610, 1), (0x301610, 2), (0x301610, 3)] + [(0x2FD8A0, i) for i in (1, 2, 4, 5, 6)]    # rows of 0x38 bytes in the 9.2 description

P = [
    # version: the driver takes major/minor out of the register; ours says 10.1 and is described as 9.2
    (0x102424, w(0x53106D48), w(0x52800048), 'minor = 2'), (0x102428, w(0x531C7D49), w(0x52800129), 'major = 9'),
    (0x102EC8, w(0x531C7D49), w(0x52800129), 'major = 9 (second place)'), (0x102ECC, w(0x53106D48), w(0x52800048), 'minor = 2 (second place)'),
    # DSI: the functions of the output stage (PHY) are only chosen for controller 2.7; ours is 2.8, same PHY generation (5.2)
    (0x16CA40, w(0x7141C13F), w(0x7142013F), 'DSI controller 2.7 -> 2.8'),
    # its caller never fills the lane mask (field 54), so only the clock lane would be on (PHY 0A0 = 10). Our panel has 4 lanes: 1F, as Android writes it
    (0x1A6604, w(0xB9405668), w(0x528001E8), 'DSI output stage: 4 data lanes'),
    # diagnostic log on request: its list of clock states reads the laptop's clock addresses
    (0x121648, w(0x54001AE1), w(0x140000D7), 'diagnostic log without the clock list'),
    # number of blocks (capability structure, filled by 12beb8)
    (0x12BF00, w(0xD2C0008A), w(0xD2C0004A), 'VIG pipes 4 -> 2'), (0x12BF04, w(0xD28000C9), w(0xD28000A9), 'DMA pipes 6 -> 5'),
    (0x12C178, w(6, 11), w(4, 11), 'mixers 6 -> 4'), (0x12C180, w(4, 2), w(3, 1), 'colour units 4 -> 3, write-back clients 2 -> 1 (the second one sits at A9230)'), (0x12C188, w(6, 2), w(4, 2), 'control paths 6 -> 4'),
    (0x12C190, w(9, 6), w(4, 4), 'interfaces 9 -> 4, ping-pong 6 -> 4'), (0x12C1B0, w(8, 0x7E), w(8, 0x0E), 'DSC units 1-3'),
    (0x12BF24, w(0xD2C00049), w(0xD2C00029), 'memory interfaces 2 -> 1'), (0x12BF48, w(0x321F212A), w(0x321F0D2A), 'interfaces 1-4'), (0x12BF50, w(0x321F1529), w(0x321F0D29), 'mixers 1-4'),
    (0x12BF5C, w(0x52810809, 0x2A090149), w(0x321A0149, 0x52800063), 'no second block at AC000 (flags | 40 instead of | 840); w3 = 3'), (0x12BF78, w(0xB9008E8C), w(0xB9008E83), 'LTM units 4 -> 3 (w3)'),
    # tables of the 9.2 description
    (0x287C50, w(4), w(2), 'VIG pipes'), (0x287E80, w(6), w(5), 'DMA pipes'), (0x287900, w(6), w(4), 'mixers'), (0x286F20, w(4), w(3), 'colour units'),
    # limits of the core clock and of the memory traffic: 575 MHz / 29 GB/s -> 600 MHz (disp_cc_mdss_mdp_clk_src) / 23.9 GB/s (qcom,sde-max-bw-low-kbps)
    *[(t + 0x38 * i + 0x10, w(0x2245CDC0, 0), w(600000000, 0), 'core clock limit') for t, i in LIMITS], *[(t + 0x38 * i + 0x28, w(0xC088E200, 6), w(23900000000 & 0xFFFFFFFF, 23900000000 >> 32), 'memory traffic limit') for t, i in LIMITS],
    # which interface a DSI panel hangs on (rows: output type 8-11, two halves each; first number: 2 = INTF1, 3 = INTF2). Empty in 9.2, filled in 7.2 and 8.0 exactly like this
    *[(0x281800 + 16 * (16 + k), w(0), w(2 + k % 2), 'interface of a DSI panel, type %d half %d' % (8 + k // 2, k % 2)) for k in range(8)],
    (0x302428, w(7), w(1), 'outputs: only the built-in panel'), (0x301EA8, w(0x1FDE018), w(0), 'laptop: connection detection of the external screens'),
    (0x301568, w(0x15600000, 0x100000), w(0, 0), 'laptop range'), (0x301578, w(0x15700000, 0x100000), w(0, 0), 'laptop range'), (0x301588, w(0x15500000, 0x100000), w(0, 0), 'laptop range'),
]


def clock_sources():
    """byte0, pclk0, esc0 are missing in the 9.2 list (the X1 has no DSI there); positions of our chip (device_info/cc/dispcc.json, command register; the X1 has all of them 4 higher), sources as read on the phone"""
    r = [(b'disp_cc_mdss_byte0_clk', 1, 2, 0x8108), (b'disp_cc_mdss_pclk0_clk', 2, 1, 0x80A8), (b'disp_cc_mdss_esc0_clk', 3, 0, 0x8140)]
    return b''.join(n.ljust(0x40, b'\0') + w(i, 0, s, 0, 0, a) for n, i, s, a in r)


def apply(sys_, off):
    """changes a bytearray with the driver file; every old value is checked first"""
    for r, old, new, why in P:
        a = off(r)
        if bytes(sys_[a:a + len(old)]) != old: raise SystemExit('%x (%s): found %s, expected %s' % (r, why, bytes(sys_[a:a + len(old)]).hex(), old.hex()))
        sys_[a:a + len(new)] = new
    ours, n92 = clock_sources(), 26 * 0x58; a, b = off(CLOCKS_FREE), off(CLOCKS_92); room = 31 * 0x58
    sys_[a:a + room] = ours.ljust(room, b'\0')
    p = off(0x302410 + 0x48); assert struct.unpack_from('<Q', sys_, p)[0] == 0x140000000 + CLOCKS_92; struct.pack_into('<Q', sys_, p, 0x140000000 + CLOCKS_FREE)
    return len(P) + 2


if __name__ == '__main__':     # python screen_desc.py <in.sys> <out.sys>: a changed copy for the dry run
    import sys
    d = bytearray(open(sys.argv[1], 'rb').read()); pe = struct.unpack_from('<I', d, 0x3C)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]; o = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]
    sec = [struct.unpack_from('<8sIIII', d, o + 40 * i) for i in range(n)]
    print(apply(d, lambda r: next(ro + r - va for nm, vs, va, rs, ro in sec if va <= r < va + rs)), 'changes'); open(sys.argv[2], 'wb').write(d)
