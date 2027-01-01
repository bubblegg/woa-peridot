r"""Power description of the screen for the Poco F6 (used by make_pkg.py with "screen").
Structure: Qualcomm's X1-45 file (component 0 PRIMDISPLAY, part G0MD). Clocks of a DSI panel: Qualcomm's table for the SM8250 (Poco F3, G0MD component 0, SCAN control).
Numbers: this chip - clock steps of disp_cc_mdss_mdp_clk_src from its Android driver, memory limits from live.dts (qcom,sde-max-bw-low-kbps 23.9 GB/s, sde-min-dram-ib 800 MB/s).
Left out on purpose: the laptop's supplies (LDO2_J, LDO3_J), pins (0x46, 0x77, 0x4A, PMIC pins) and its DisplayPort clocks. gcc_disp_ahb/xo are always on here.
The panel's reset (pin 13): Android gives one before every set-up of the panel. Without it only the panel 36 0f 0b comes back after it slept; 42 02 0a showed noise, at full brightness.
The panel's own supplies stay on, as the firmware left them."""
N = lambda v: ('n', v, 8)   # every number 8 bytes, as in Qualcomm's file
S = lambda t: ('s', t.encode() + b'\0')
def P(*a): return ('p', [x if isinstance(x, tuple) else S(x) if isinstance(x, str) else N(x) for x in a])

MHZ = [600000000, 514000000, 402000000, 342000000, 200000000, 155000000, 100000000, 85714286, 19200000]   # hw steps, highest first
CFG = [0x47868C0, 0x47868C0, 0x23C3460, 0x23C3460, 0x23C3460, 0x124F800, 0x124F800, 0x124F800, 0x124F800]    # speed of the register bus with them (75, 37.5, 19.2 MHz)
MAXBW = 23900000 * 1000
# on in this order, off in the opposite one
CLOCKS = ['gcc_disp_hf_axi_clk', 'disp_cc_mdss_rscc_ahb_clk', 'disp_cc_mdss_rscc_vsync_clk', 'disp_cc_mdss_ahb_clk', 'disp_cc_mdss_vsync_clk', 'disp_cc_mdss_mdp_clk', 'disp_cc_mdss_mdp_lut_clk',
          'disp_cc_mdss_pclk0_clk', 'disp_cc_mdss_esc0_clk', 'disp_cc_mdss_byte0_clk', 'disp_cc_mdss_byte0_intf_clk']
MDP, HF_S, HF_M, EBI, CPU, REG = 'ICBID_MASTER_MDP0', 'ICBID_SLAVE_MNOC_HF_MEM_NOC', 'ICBID_MASTER_MNOC_HF_MEM_NOC', 'ICBID_SLAVE_EBI1', 'ICBID_MASTER_APPSS_PROC', 'ICBID_SLAVE_DISPLAY_CFG'

def clk(name, *a): return P('CLOCK', P(name, *a))
def reset(level): return P('TLMMGPIO', P(13, level, 0, 1, *((0, 3) if level else (1, 0))))      # pin, level, function gpio, output, pull (none / down), strength (8 / 2 mA): sde_dsi_active / _suspend in live.dts
def wait(ms): return P('DELAY', P(ms))
def bus(m, s, ib, ab): return P('BUSARB', P(3, m, s, ib, ab))
def adj(s, p): return P('PSTATE_ADJUST', P(s, p))
def end(p=0, dump=True): return [P(n, p) for n in ('PRELOAD_PSTATE', 'PREPARE_PSTATE', 'ABANDON_PSTATE') + (('CRASHDUMP_PSTATE',) if dump else ())]

def memory_steps(first, component):
    """(speed, note) of the laptop's EBI list: plain amounts of bytes per second, all below this chip's limit"""
    s = next(e[1] for e in component if e[0] == 'p' and any(k[0] == 's' and k[1].startswith(b'INTERNAL1_EBI_BANDWIDTH') for k in e[1]))
    r = [(e[1][2][1], e[1][3][1]) for e in s if e[0] == 'p']; assert len(r) == 50 and r[-1][0] == 0 and r[0][0] <= MAXBW and r == sorted(r, reverse=True), r
    return r

def component(first, c):
    """the driver's side: component 0 with its adjustable steps; returns the memory list for g0md()"""
    bw = memory_steps(first, c)
    s = next(e[1] for e in c if e[0] == 'p' and any(k[0] == 's' and k[1].startswith(b'INTERNAL1_CORE_CLOCK') for k in e[1]))
    rows = [e for e in s if e[0] == 'p']; at = s.index(rows[0]); assert len(rows) == 11
    out = []
    for i, hz in enumerate(MHZ + [0]):   # the third number (1 to 3) as in the laptop's row of about the same speed
        near = min((r[1] for r in rows if (r[1][2][1] == 0) == (hz == 0)), key=lambda r: abs(r[2][1] - hz)); x = list(near); w = max(x[2][2], 4); x[1] = ('n', i, x[1][2]); x[2] = ('n', hz, w); out.append(('p', x))
    s[at:] = out; n = next(i for i, e in enumerate(s) if e[0] == 'n' and e[1] == 11); s[n] = ('n', len(out), s[n][2])
    return bw

def g0md(bw):
    """the power driver's side. No PRELOAD_FSTATE (the laptop has 0): our power driver then runs the EXIT program itself when the device is bound, which holds the vote for the supply.
    Set 1 (its own vote for the switch, on from the start) goes off and on with the component: votes count per client, it would keep the switch on for ever"""
    # the reset, long enough for all three panels (down 5 / 1 / 10 ms, then up 45 / 11 / 10 ms before the first command). The driver sends the whole set-up after every 'on', at its first start, too
    on = [bus(MDP, EBI, 0x2FAF0800, 0)] + [clk(c, 1) for c in CLOCKS] + [reset(0), wait(10), reset(1), wait(45)]
    off = [reset(0)] + [clk(c, 2) for c in CLOCKS[::-1]] + [bus(MDP, EBI, 0, 0)]
    f0 = P('FSTATE', 0)
    f1 = P('FSTATE', 1,
           P('ENTER', adj(2, 1), adj(3, len(MHZ)), adj(4, len(bw) - 1), adj(5, 1), adj(1, 1), P('FOOTSWITCH', P('disp_cc_mdss_core_gdsc', 2, 1)), clk('disp_cc_xo_clk', 2),   # Android's order: clocks before the switch
             P('NPARESOURCE', P(1, '/arc/client/rail_mmcx', 0)), bus(CPU, REG, 0, 0)),
           P('EXIT', P('NPARESOURCE', P(1, '/arc/client/rail_mmcx', 0x40)), bus(CPU, REG, 0x23C3460, 0), clk('disp_cc_xo_clk', 1), P('FOOTSWITCH', P('disp_cc_mdss_core_gdsc', 1, 1)), adj(1, 0), adj(2, 0), adj(3, 0)))
    sets = [P('PSTATE_SET', 0, 0, P('PSTATE', 0), P('PSTATE', 1), *end(0, False)),
            P('PSTATE_SET', 1, 1, P('PSTATE', 0, P('FOOTSWITCH', P('disp_cc_mdss_core_gdsc', 1, 1))), P('PSTATE', 1, P('FOOTSWITCH', P('disp_cc_mdss_core_gdsc', 2, 1)))),
            P('PSTATE_SET', 2, 0, P('PSTATE', 0, *on), P('PSTATE', 1, *off), *end()),
            P('PSTATE_SET', 3, 0, *[P('PSTATE', i, clk('disp_cc_mdss_mdp_clk', 3, hz, 1), bus(CPU, REG, r, 0)) for i, (hz, r) in enumerate(zip(MHZ + [0], CFG + [0]))], *end()),
            P('PSTATE_SET', 4, 0, *[P('PSTATE', i, bus(MDP, HF_S, 0, v), bus(HF_M, EBI, 0, v)) for i, (v, _) in enumerate(bw)], *end(0x23)),
            P('PSTATE_SET', 5, 0, P('PSTATE', 0, bus(MDP, HF_S, 0, 0), bus(HF_M, EBI, 0x35A4E900, 0)), P('PSTATE', 1, bus(MDP, HF_S, 0, 0), bus(HF_M, EBI, 0, 0)), *end(0, False)),
            P('PSTATE_SET', 6, 0, *[P('PSTATE', i) for i in range(4)], *end(0, False))]   # brightness goes to the panel as a command, no pin
    return [P('DEVICE', 0x82, '\\_SB.GPU0', P('COMPONENT', 0, f0, f1, P('INIT_FSTATE', 1), P('ABANDON_FSTATE', 0), *sets))]
