r"""Poco F6: extra ACPI table (SSDT) with our devices, next to upstream's DSDT, which stays unchanged.
  \_SB.PEP0            _HID F6WA0004 (driver f6pep, power management); _CRS: interrupt 37 (RPMh answers, SPI 5 in the
                       device tree, apps_rsc drv-2), level, active high, exclusive
     STND, TPMD        what the touch chip needs in D0 and D3. STND lists the method names spelled backwards, as in
                       Qualcomm's own tables; the driver checks every value against the limits of the device tree
  \_SB.TCH0            _HID F6WA0002 (driver f6touch), starts after PEP0
  \_SB.BTN0            _HID F6WA0003 (driver f6btn), power and volume buttons: interrupt line of the power chips' bus (SPMI arbiter), may wake the phone
  \_SB.TSNC, TSS0-2    _HID F6WA0005 / F6WA0006 (driver f6tsens), temperature sensors and one reading per zone
  \_SB.TZxx            thermal zones: Windows slows the CPUs of a zone down (_PSV) and shuts down at _CRT
  \_SB.PMGL            _HID F6WA0007 (driver f6pmgl), USB-C port, charger and battery through the ADSP: shared memory, doorbell block and
                       its interrupt; connector CON0 with the port's _PLD
  \_SB.URS0._DEP       the USB port starts after PMGL
  \_SB.URS0.USB0.RHUB  root hub port PRT1 with the same _PLD (as in the F3's working table)
  \_SB.CPUn._LPI       only with --idle: sleep states of the cores
  \_SB.SYSM            only with --cluster (needs --idle): container around the cores with the state they share, L3 cache off. The cores are then
                       \_SB.SYSM.CPUn; writes a changed DSDT, because only the table that defines them can put them there
  \_SB.IPCC, GLNK, IPC0, TFTP, PDSR  only with --glink: doorbell (driver f6ipcc), Qualcomm's connection driver (qcglink7280) and message router (qcipcrouter7280), which the Wi-Fi drivers need. The
                       shared memory then belongs to qcglink, and PMGL has no resources: f6pmgl works through qcglink
  \_SB.RPEN, PILC, WPSS  only with --glink: states of the other processors (qcrpen), loader record (own f6load), Wi-Fi processor (qcsubsys7280)
  \_SB.SND0, RPC0, SNS0  only with --glink: speakers (f6snd), files for the sensor hub (f6rpc), motion sensor (f6sns); no resources, only so that Windows installs their drivers by itself
  \_SB.GIO0, UR11, BTH0  only with --bt: the chip's pins (qcgpio), serial port QUP1 SE2 (qcuart8380) and the Bluetooth chip on it (driver package f6bt)
  \_SB.GPU0            only with --screen: display class (_CLS 3.0.0), so Windows' basic display driver runs as a real adapter and calls the panel built in
  \_SB.GPU0            with --panels <folder> (needs --gpu, instead of --screen): the graphics chip also gets the screen: registers, interrupt, panel description (_ROM), brightness (BLCP).
                       The phone was built with three screens; \_SB.PNLT (in the DSDT, needs --cluster) is the number of the one at hand, filled in at every start by our AcpiTableUpdateLib
  \_SB.MMU1, MMU0      only with --gpu: memory unit (SMMU) of the graphics chip and the one of all other devices, driver package f6smmu (Qualcomm's qcsmmu8380) from version 2604 on,
                       which touches only the screen's entry of MMU0. Never declare MMU0 with the laptop's own settings, see there
usage: make_ssdt.py <DSDT.aml> <out F6TYPEC.aml> [<out file: TPMD as Windows hands it to the driver, for tests>] [--glink] [--bt] [--screen | --panels <folder>] [--gpu] [--cluster <out DSDT>] [--idle <out GTDT> <GTDT.aml>]
"""
import os, re, struct, sys, uuid

cluster = None
glink = '--glink' in sys.argv
if glink: sys.argv.remove('--glink')
bt = '--bt' in sys.argv
if bt: sys.argv.remove('--bt')
screen = '--screen' in sys.argv
if screen: sys.argv.remove('--screen')
panel = []
if '--panels' in sys.argv:       # <name>.xml in the order of the numbers, which the start firmware gives (F6Panel.h)
    k = sys.argv.index('--panels'); PANELS = re.findall(r'"(\w+)"', re.search(r'define F6_PANEL_NAMES(.*)', open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'f6drivers', 'PlatformSecLib', 'F6Panel.h'), encoding='utf-8').read())[1])
    panel = [open(os.path.join(sys.argv[k + 1], n + '.xml'), 'rb').read() for n in PANELS]; del sys.argv[k:k + 2]
gpu = '--gpu' in sys.argv
if gpu: sys.argv.remove('--gpu')
if '--cluster' in sys.argv: k = sys.argv.index('--cluster'); cluster = sys.argv[k + 1]; del sys.argv[k:k + 2]
dsdt = open(sys.argv[1], 'rb').read()
need = lambda ok, m: ok or sys.exit('STOP: ' + m)
need(not panel or gpu and not screen, '--panels needs --gpu and excludes --screen')
for n, x in zip(PANELS if panel else (), panel): need(0x100 < len(x) < 0x8000 and x.startswith(b'<?xml') and b'\0' not in x and b'<PanelDescription>' + n.replace('_', ' ').encode() in x, 'panel description ' + n)
need(not gpu or cluster, '--gpu needs --cluster (the entry SOSI goes into the main table)'); need(b'SOSI' not in dsdt, 'SOSI exists already')
need(dsdt[:4] == b'DSDT' and struct.unpack_from('<I', dsdt, 4)[0] == len(dsdt) and sum(dsdt) & 255 == 0, 'DSDT damaged')
for s in (b'URS0', b'USB0', b'UFN0'):
    need(dsdt.count(b'\x5b\x82') and s in dsdt, s.decode() + ' missing')
for s in (b'TYC0', b'RHUB', b'PRT1', b'_DEP', b'PEP0', b'TCH0', b'BTN0', b'TSNC', b'TSS0', b'TZCL', b'TZCM', b'TZSC', b'TZGP', b'PMGL', b'IPCC', b'GLNK', b'IPC0', b'TFTP', b'PDSR', b'RPEN', b'SND0', b'RPC0', b'SNS0', b'WPSS', b'QWLN', b'GIO0', b'UR11', b'BTH0', b'GPU0', b'MMU0', b'MMU1', b'IMM0', b'IMM1', b'PIC0', b'RESI', b'BLCP', b'PCF0', b'PNLT'):
    need(s not in dsdt, s.decode() + ' exists already')
# the port's _PLD exactly as upstream has it: Name(_PLD, Package(1){Buffer(20){..}})
plds = set(); i = -1
while (i := dsdt.find(b'\x08_PLD\x12', i + 1)) >= 0:
    j = i + 6; need(dsdt[j] < 0x40, '_PLD length'); e = j + dsdt[j]; body = dsdt[j + 1:e]
    need(body[0] == 1 and body[1] == 0x11 and body[2] < 0x40 and body[3:5] == b'\x0a\x14', '_PLD form'); d = body[5:]
    need(len(d) == 20, f'_PLD size {len(d)}'); plds.add(d)
need(len(plds) == 1, f'{len(plds)} different _PLD values')
PLD = plds.pop()


def pkg(body):                                         # PkgLength counts its own bytes
    for n in (1, 2, 3):
        t = len(body) + n
        if n == 1 and t < 0x40: return bytes([t]) + body
        if n == 2 and t < 0x1000: return bytes([0x40 | t & 15, t >> 4]) + body
        if n == 3 and t < 0x100000: return bytes([0x80 | t & 15, t >> 4 & 255, t >> 12]) + body


def path(p):
    s = [x.ljust(4, '_').encode() for x in p.lstrip('\\').split('.')]
    return (b'\\' if p[0] == '\\' else b'') + {1: b'', 2: b'\x2e'}.get(len(s), b'\x2f' + bytes([len(s)])) + b''.join(s)


name = lambda n, v: b'\x08' + path(n) + v
dev = lambda n, *b: b'\x5b\x82' + pkg(path(n) + b''.join(b))
scope = lambda n, *b: b'\x10' + pkg(path(n) + b''.join(b))
string = lambda s: b'\x0d' + s.encode() + b'\0'
package = lambda *e: b'\x12' + pkg(bytes([len(e)]) + b''.join(e))
buf = lambda d: b'\x11' + pkg((b'\x0a' + bytes([len(d)]) if len(d) < 256 else b'\x0b' + struct.pack('<H', len(d))) + d)
method = lambda n, v: b'\x14' + pkg(path(n) + b'\x00\xa4' + v)      # no arguments, not serialized, Return (v)
num = lambda v: bytes([v]) if v < 2 else b'\x0a' + bytes([v]) if v < 0x100 else b'\x0b' + struct.pack('<H', v) if v < 0x10000 else b'\x0c' + struct.pack('<I', v)
ZERO, ONE = b'\x00', b'\x01'
CPU = lambda c: f'\\_SB.SYSM.CPU{c}' if cluster else f'\\_SB.CPU{c}'
port = name('_UPC', package(ONE, b'\x0a\x09', ZERO, ZERO)) + name('_PLD', package(buf(PLD)))
aml_of = lambda x: package(*map(aml_of, x)) if isinstance(x, list) else string(x) if isinstance(x, str) else num(x)


def aeob(x):                                           # the same value the way ACPI.sys gives it to a driver
    if isinstance(x, list): t, d = 3, b''.join(map(aeob, x))
    elif isinstance(x, str): t, d = 1, x.encode() + b'\0'
    else: t, d = 0, struct.pack('<I', x)
    return struct.pack('<HH', t, len(d)) + d.ljust(4, b'\0')


# touch, limits of the device tree (min = max): ldob23 1.8 V for the signals, ldob13 3.3 V for the chip.
# fields: kind (1 = LDO), microvolts, on, mode (7 = high power), headroom
ldo = lambda n, uv: ['PMICVREGVOTE', [f'PPP_RESOURCE_ID_{n}', 1, uv, 1 if uv else 0, 7 if uv else 0, 0]]
TOUCH = [['DEVICE', '\\_SB.TCH0',
          ['DSTATE', 0, ldo('LDO23_B', 1800000), ldo('LDO13_B', 3300000), ['DELAY', [5]]],
          ['DSTATE', 3, ldo('LDO13_B', 0), ldo('LDO23_B', 0)]]]
# Wi-Fi card, node qcom,wcn6750: vdd-1.8-xo = smpb1 (at least 1.856 V) and vdd-1.3-rfa = smpb2 (at least 1.256 V). Android (icnss2, icnss_hw_power_on) holds both
# as long as its card driver is loaded. The third one, vdd-cx-mx = smpb3, it only holds until the firmware is ready (last number of its -config, need_unvote);
# after that the Wi-Fi processor asks for it by itself. Measured: holding these supplies (also smpb3 at 972 mV, build wlan4) cures neither the stop after the
# first short sleep (whal_wmac_transition_to_fw_control) nor the one while receiving (whalRxMpduPop). kind 2 = SMPS, mode 6 = automatic; the PEP keeps a higher voltage or mode of the boot firmware
smps = lambda n, uv: ['PMICVREGVOTE', [f'PPP_RESOURCE_ID_{n}', 2, uv, 1 if uv else 0, 6 if uv else 0, 0]]
WLAN = [['DEVICE', '\\_SB.WPSS.QWLN',
         ['DSTATE', 0, smps('SMPS1_B', 1856000), smps('SMPS2_B', 1256000), ['DELAY', [1]]],
         ['DSTATE', 2, smps('SMPS1_B', 1856000), smps('SMPS2_B', 1256000)],      # asleep with the connection kept: the firmware goes on running
         ['DSTATE', 3, smps('SMPS2_B', 0), smps('SMPS1_B', 0)]]] if glink else []
POWER = TOUCH + WLAN
irq = b'\x89\x06\x00\x01\x01' + struct.pack('<I', 37) + b'\x79\x00'  # extended interrupt: consumer, level, high, exclusive; end tag

# Temperature. Sensors, registers and interrupts from the device tree (tsens0 0xC228000 14 sensors, tsens1 0xC229000 16 sensors,
# "uplow" SPI 506 / 507 = GSIV 538 / 539). Bits: tsens0 sensor n = n, tsens1 sensor n = 14 + n.
# 90 C: just below the 95 C at which this chip brakes by itself. 115 C: the last orderly way out, 5 C below the hardware's own: the boot software
# sets a maximum of 120 C for every sensor, with reset (xbl_config, TsensBspSettings: nsThresholdMaxDeciDegC, bPSHoldResetEn). Linux has 115 C for the
# SM8650 too. It was 110 C: the graphics chip's peaks of a few hundredths of a second (108.5 C measured, average 92 C) switched the phone off.
# passive steps: change in % = TC1 * (T - T before) + TC2 * (T - _PSV), every TSP/10 s. TC1 = 0: this chip jumps by 40 C in half a second, with
# TC1 = 2 (F3) the speed swung between maximum and minimum every second. TC2 = 1: measured, 1 % of speed is worth about 1 C
tk = lambda c: num(2732 + 10 * c)
TM = b''.join(b'\x86\x09\x00\x01' + struct.pack('<II', a, 0x200) for a in (0xC228000, 0xC229000))
TMI = b''.join(b'\x89\x06\x00\x01\x01' + struct.pack('<I', g) for g in (538, 539))
bits = lambda a, b: sum(1 << n for n in range(a, b + 1))
# CPU3-6 and CPU7 share one zone: measured, the hardware runs both groups at the faster group's level, so slowing one alone has no effect
ZONES = [('TZCL', bits(15, 17), range(0, 3), 90, 0), ('TZCM', bits(3, 13), range(3, 8), 90, 0), ('TZSC', bits(0, 29), range(0, 8), 100, 115)]   # little cores, middle + big, whole chip
# Graphics chip: gpuss-0..3 = tsens1 sensors 8-11. Windows hands the limit to the graphics driver, which leaves out the speed steps above it. Android slows down from 95 C on (tj_cfg)
# and looks every 10 ms, Windows every 0.1 s at best, and at 1100 MHz the chip goes from 51 to 99 C within one second: so from 92 C on. Measured with 95 C: TC1 0 TC2 1 every 0.5 s
# (as for the processors) steady at 95-97 C, but 102.6 C at the start; Qualcomm's values for the SM8650 (1 / 2 / 0.2 s) swing between 88 and 106 C. Every 0.1 s, together with the
# slower climb set in f6gfx (IncreaseFilterBw): below 106 C in the model even when the processor has warmed everything to 82 C before
if gpu: ZONES.append(('TZGP', bits(22, 25), None, 92, 0, 0, 1, 1))
MSTHERM = uuid.UUID('14d399cd-7a27-4b18-8fb4-7cb7b9f4e500').bytes_le    # function 2: name of the sensor device
when = lambda c, *b: b'\xa0' + pkg(c + b''.join(b))
same = lambda a, b: b'\x93' + a + b
give = lambda v: b'\xa4' + v


def panel_methods(xmls):
    """_ROM(offset, length, 0): the description of the screen at hand (PNLT) in pieces of at most 4 KB, one zero byte behind the end, as in Qualcomm's tables.
    _STA: a screen we do not know gets no description of another one, the graphics chip is then absent: Windows keeps the picture of the boot firmware.
    BLCP(brightness 0-0xFFFF, the same in nits): the panel command for it: length, then 0x39 (long write), 0x51 (brightness), high byte, low byte; ends with length 0.
    0x877 = mdss-dsi-fac-bl-max-level, 4 = bl-min-level of the panel's node; the high byte goes first (bl-inverted-dbv)."""
    L0, L1, L2, A0, A1 = b'\x60', b'\x61', b'\x62', b'\x68', b'\x69'; size = b'\x87' + L2; kind = path('\\_SB.PNLT')
    op = lambda o, a, b, t=ZERO: bytes([o]) + a + b + t
    store = lambda v, t: b'\x70' + v + t
    meth = lambda n, args, *b: b'\x14' + pkg(path(n) + bytes([args | 8]) + b''.join(b))   # serialized
    rom = meth('_ROM', 3, *(when(same(kind, num(i)), store(path(f'PCF{i}'), L2)) for i in range(len(xmls))), when(b'\x92\x95' + A0 + size, give(buf(b'\0'))), store(A1, L1), when(b'\x94' + L1 + num(0x1000), store(num(0x1000), L1)),
               when(b'\x94' + op(0x72, A0, L1) + size, op(0x74, size, A0, L1)), b'\x5b\x13' + L2 + op(0x77, A0, num(8)) + op(0x77, L1, num(8)) + b'RBUF', give(b'RBUF'))
    at = lambda k: b'\x88LBUF' + num(k) + ZERO
    lev = meth('BLCP', 2, name('LBUF', buf(bytes([4, 0, 0, 0, 0x39, 0x51, 0, 0, 0, 0, 0, 0]))), b'\x78' + op(0x77, A0, num(0x877)) + num(0xFFFF) + ZERO + L0,
               when(b'\x95' + L0 + num(4), store(num(4), L0)), store(op(0x7A, L0, num(8)), at(6)), store(op(0x7B, L0, num(255)), at(7)), give(b'LBUF'))
    sta = meth('_STA', 0, when(b'\x92\x95' + kind + num(len(xmls)), give(ZERO)), give(num(15)))
    return sta + b''.join(name(f'PCF{i}', buf(x)) for i, x in enumerate(xmls)) + rom + lev


def zone(n, i, cpus, psv, crt, tc1=0, tc2=1, tsp=5):
    dsm = b'\x14' + pkg(path('_DSM') + b'\x04' + when(same(b'\x68', buf(MSTHERM)), when(same(b'\x6a', ZERO), give(buf(b'\x05'))),
                                                     when(same(b'\x6a', num(2)), give(string(f'\\_SB.TSS{i}')))) + give(buf(b'\x00')))
    return b'\x5b\x85' + pkg(path(n) + dsm + name('_DEP', package(path(f'\\_SB.TSS{i}'))) + name('_TZD', package(*(path(CPU(c)) for c in cpus) if cpus else [path('\\_SB.GPU0')])) +
                             name('_PSV', tk(psv)) + (name('_CRT', tk(crt)) if crt else b'') + name('_MTL', num(20)) + name('_TC1', num(tc1)) +
                             name('_TC2', num(tc2)) + name('_TSP', num(tsp)) + name('_TZP', ZERO))


aml = scope('\\_SB', dev('PEP0', name('_HID', string('F6WA0004')), name('_UID', ZERO), name('_CRS', buf(irq)),
                          method('STND', aml_of(['TPMD'[::-1]])), method('TPMD', aml_of(POWER))))
aml += scope('\\_SB', dev('TCH0', name('_HID', string('F6WA0002')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.PEP0')))))
# buttons: spmi@c42d000 "periph_irq" = PDC pin 1; qcom,pdc-ranges puts pins 0-93 on SPI 480 and up, so SPI 481 = GSIV 513; level, active high, exclusive, wakes (flag 0x10)
aml += scope('\\_SB', dev('BTN0', name('_HID', string('F6WA0003')), name('_UID', ZERO), name('_CRS', buf(b'\x89\x06\x00\x11\x01' + struct.pack('<I', 32 + 480 + 1) + b'\x79\x00'))))
aml += scope('\\_SB', dev('TSNC', name('_HID', string('F6WA0005')), name('_UID', ZERO), name('_CRS', buf(TM + TMI + b'\x79\x00'))),
             *(dev(f'TSS{i}', name('_HID', string('F6WA0006')), name('_UID', num(i)), name('_DEP', package(path('\\_SB.TSNC'))), name('TSCF', num(z[1]))) for i, z in enumerate(ZONES)),
             *(zone(z[0], i, *z[2:]) for i, z in enumerate(ZONES) if z[2]))   # the graphics chip's zone follows after GPU0
# shared memory (smem_region) and doorbell (qcom,ipcc@406000, SPI 229 = GSIV 261) from the device tree
fixed = lambda a, n: b'\x86\x09\x00\x01' + struct.pack('<II', a, n)
bell = fixed(0x406000, 0x1000) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 261) + b'\x79\x00'
if glink:
    # qcglink finds the shared memory by itself (through 0x1FD4000, where the boot loader notes its address)
    aml += scope('\\_SB', dev('IPCC', name('_HID', string('F6WA0008')), name('_UID', ZERO), name('_CRS', buf(bell))),
                 dev('GLNK', name('_HID', string('QCOM0A84')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.IPCC')))),
                 # the router of Qualcomm's messages (qcipcrouter7280); it has no resources, it works through GLNK
                 dev('IPC0', name('_HID', string('QCOM0A0D')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.GLNK')))),
                 # file service (QcTftpKmdf) and service list (qcpdsr) for the other processors; no resources, they work through IPC0
                 dev('TFTP', name('_HID', string('QCOM06DC')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.IPC0')))),
                 dev('PDSR', name('_HID', string('QCOM06DF')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.GLNK'), path('\\_SB.IPC0')))),
                 # states of the other processors, told to all who want to know (qcrpen); software only, no resources
                 dev('RPEN', name('_HID', string('QCOM06E1')), name('_UID', ZERO)),
                 # answers qcsubsys in place of Qualcomm's loader (own driver f6load, only a record, no resources). Qualcomm's qcpil needs QcTrEE_i,
                 # and that one a secure app (qcom.tz.tpm) this phone does not have
                 dev('PILC', name('_HID', string('F6WA0009')), name('_UID', ZERO)),
                 # speakers, files for the sensor hub, motion sensor: our own drivers, which reach the audio processor through GLNK and IPC0. Up to image video3 a script made these
                 # devices (ROOT\F6SND, F6RPC, F6SNS); they must be gone before an image with these entries starts, two of one kind must not run
                 dev('SND0', name('_HID', string('F6WA000E')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.GLNK'), path('\\_SB.IPC0')))),
                 dev('RPC0', name('_HID', string('F6WA000F')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.GLNK')))),
                 dev('SNS0', name('_HID', string('F6WA0010')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.IPC0'), path('\\_SB.RPC0')))),
                 # the Wi-Fi processor (qcsubsys7280 with our settings f6wpss). Its only resource is the watchdog, "wdog" of remoteproc-wpss@9bb00000:
                 # SPI 200 = GSIV 232, edge, active high, exclusive. No _SUB: with that of a 7280 board Windows would take Qualcomm's settings for it
                 dev('WPSS', name('_HID', string('QCOM0AE2')), name('_UID', ZERO), name('_CCA', ONE), name('_CRS', buf(b'\x89\x06\x00\x03\x01' + struct.pack('<I', 32 + 200) + b'\x79\x00')),
                     name('_DEP', package(*(path('\\_SB.' + d) for d in ('PEP0', 'RPEN', 'GLNK', 'IPC0', 'TFTP', 'PDSR', 'PILC')))),
                     # the Wi-Fi card. qcsubsys makes the device (name QWLN and hardware id from its settings, key Desktop\0), ACPI adds the resources to
                     # the child with this address. Node qcom,wcn6750: MSI address 0x17110040, reserved memory wlan_msa_region, SPI 768-799 = GSIV 800-831,
                     # edge, active high, exclusive. qcwlan7280 needs the two memory ranges in this order. _CCA 1 = "dma-coherent":
                      # the card shares the caches of the processors (F6AdspDxe marks its accesses that way, SMMU_PASS)
                     # Everything about sleeping as in Qualcomm's own tables for THIS card (WCN6750 at the 7325/7280: Xiaomi lisa and Samsung a52sxq, both the same; same
                     # numbers 800-831): may sleep in D3 and wake from there, and only number 28 (GSIV 828) may wake. qcwlan7280's interrupt routine has a case of
                     # its own for number 28. Never another one: on number 2 (the firmware's answers, taken from tables of a different card) Windows took the answer to the
                     # driver's last orders before the sleep for a wake-up, and the line then fired without end (0x133) or the Wi-Fi processor crashed.
                     # _PRR: the card can be reset, with empty methods as there. Needs f6load 1.0.6.0 or newer (wifi.c), or the firmware crashes when the card sleeps
                     dev('QWLN', name('_ADR', ZERO), name('_CCA', ONE), name('_DEP', package(*(path('\\_SB.' + d) for d in ('PEP0',) + (('MMU0',) if gpu else ()) + ('IPC0',)))),
                         name('_PRW', package(ZERO, ZERO)), name('_S0W', num(3)), name('_S4W', num(3)), name('_PRR', package(path('\\_SB.WPSS.QWLN.WRST'))),
                         name('_CRS', buf(fixed(0x17110040, 0x10) + fixed(0xA6400000, 0xC00000) +
                         b''.join(b'\x89\x06\x00' + (b'\x13' if k == 28 else b'\x03') + b'\x01' + struct.pack('<I', 800 + k) for k in range(32)) + b'\x79\x00')),
                         b'\x5b\x84' + pkg(path('WRST') + b'\x05\x00\x00' + method('_STA', num(15)) + b''.join(b'\x14' + pkg(path(m) + b'\x00') for m in ('_ON', '_OFF', '_RST'))))))
if bt:
    # one pin of the chip as an interrupt or as a normal pin (ACPI 6.5, 6.4.3.8.1): flags of the kind, pull (2 = down), pin. Checked against the F3's table form
    def gpio(kind, flags, pull, pin, of='\\_SB.GIO0'):
        n = of.encode() + b'\0'
        body = b'\x01' + bytes([kind]) + struct.pack('<HHBHHHBHHH', 1, flags, pull, 0, 0, 0x17, 0, 0x19, 0x19 + len(n), 0) + struct.pack('<H', pin) + n
        return b'\x8c' + struct.pack('<H', len(body)) + body
    # serial line (6.4.3.8.2.3, revision 1 as in the tables of shipped phones): 115200, 8 bits, 1 stop bit, hardware flow control, no parity, lines RTS and CTS (0xC0), buffers 32 bytes
    def uart(of):
        body = b'\x01\x00\x03\x02' + struct.pack('<HBH', 1 | 1 << 2 | 3 << 4, 1, 10) + struct.pack('<IHHBB', 115200, 0x20, 0x20, 0, 0xC0) + of.encode() + b'\0'
        return b'\x8e' + struct.pack('<H', len(body)) + body
    END = b'\x79\x00'
    # Pins: pinctrl@f000000, registers from 0xF100000 on, 0x1000 per pin, 179 pins (OFNI, asked for by qcgpio), SPI 208 = GSIV 240, level, high, shared.
    # EXACTLY ONE interrupt: with more, qcgpio works on the wake-up controller through fixed addresses that are the RPMh command channel on this chip
    aml += scope('\\_SB', dev('GIO0', name('_HID', string('QCOM0A0C')), name('_UID', ZERO),
                              name('_CRS', buf(fixed(0xF100000, 179 * 0x1000) + b'\x89\x06\x00\x09\x01' + struct.pack('<I', 240) + END)), method('OFNI', buf(b'\xb3\x00'))),
                 # Serial port qcom,qup_uart@888000 (QUP1 SE2), SPI 584 = GSIV 616, wake-up by the receiving pin 43. Driver qcuart8380 (Qualcomm's package unchanged): the one for the 7280 (QCOM0A16)
                 # reads the size of the buffers from 6 bits only and sees 0 here instead of 128. The name and _UID 11 choose the entry in
                 # the driver's own power table (BSRC_UART_4Wire_1.bin): wrapper 1 SE2, pins 40-43, the same as on this phone (our copy from f6uart: pull-up on pin 43). _STR is read by the driver
                 dev('UR11', name('_HID', string('QCOM0C16')), name('_UID', num(11)), name('_DEP', package(path('\\_SB.PEP0'), path('\\_SB.GIO0'))), name('_CCA', ZERO),
                     name('_STR', buf('QUP_1_SE_2,4W,BT\0'.encode('utf-16le'))),
                     name('_CRS', buf(fixed(0x888000, 0x4000) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 32 + 584) + gpio(0, 3, 2, 43) + END))),
                 # Bluetooth half of the wcn6750: serial line and on switch, pin 156 (F6AdspDxe prepares it: the pin belongs to the audio side otherwise)
                 dev('BTH0', name('_HID', string('QCOM0A6B')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.PEP0'), path('\\_SB.GIO0'), path('\\_SB.UR11'))),
                     name('_PRW', package(ZERO, ZERO)), name('_S4W', num(2)), name('_S0W', num(2)), name('_CRS', buf(uart('\\_SB.UR11') + gpio(1, 0, 2, 156) + END))))
if screen:
    # The graphics part of the chip, only as a class so far (no driver of its own yet). Without it BasicDisplay runs as the emergency device ROOT\BASICDISPLAY, which never says
    # what kind of screen it has; Windows then takes the panel for an external one and refuses to turn it. As ACPI\CLS_0003&SUBCLS_0000 (display.inf) it asks for the
    # role of the device (FADT: 8 = tablet) and reports the panel as built in. Memory: the picture the boot firmware leaves behind (cont_splash_region, 0xE3940000)
    # With --gpu it is called PIC0: the name GPU0 is what Qualcomm's driver wants for the real chip
    aml += scope('\\_SB', dev('PIC0' if gpu else 'GPU0', name('_HID', string('F6WA000A')), name('_CLS', package(num(3), ZERO, ZERO)), name('_UID', ZERO), name('_CCA', ZERO), name('_CRS', buf(fixed(0xE3940000, 0x2B00000) + b'\x79\x00'))))
if gpu:
    # Node kgsl-smmu@3da0000: one interrupt per context, SPI 677-683 = GSIV 709-715 for contexts 0-6 (the driver connects the n-th one to context n; the first of the node, SPI 673,
    # is for the whole unit, the driver has no place for it). EDGE as in Qualcomm's table for the SM8550, not level as in the node: the driver clears a fault only
    # later in its DPC, a level interrupt would come back at once and never let the DPC run. HID and _UID 1 (= "Parameters\\1" in f6smmu.inf) as in the SM8550's table
    aml += scope('\\_SB', dev('MMU1', name('_HID', string('QCOM0C09')), name('_UID', ONE), name('_DEP', package(path('\\_SB.PEP0'))),
                              name('_CRS', buf(fixed(0x3DA0000, 0x40000) + b''.join(b'\x89\x06\x00\x03\x01' + struct.pack('<I', 32 + 677 + k) for k in range(7)) + b'\x79\x00'))),
                 # Qualcomm's software layer above it, driver package f6iommu; _UID = number of the memory unit it belongs to
                 dev('IMM1', name('_HID', string('QCOM068F')), name('_UID', ONE), name('_DEP', package(path('\\_SB.MMU1')))),
                 # The memory unit of all other devices, apps-smmu@15000000, for the screen's and the video unit's streams only (f6smmu.inf has just those). The screen's entry is made by the boot
                 # firmware with bank 2; the n-th interrupt belongs to bank n, video has banks 10-14, so fifteen are needed: SPI 97-111 = GSIV 129-143 (the first of the node, SPI 65, is for the whole unit)
                 dev('MMU0', name('_HID', string('QCOM0C09')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.PEP0'))),
                     name('_CRS', buf(fixed(0x15000000, 0x100000) + b''.join(b'\x89\x06\x00\x03\x01' + struct.pack('<I', 32 + 97 + k) for k in range(15)) + b'\x79\x00'))),
                 dev('IMM0', name('_HID', string('QCOM068F')), name('_UID', ZERO), name('_DEP', package(path('\\_SB.MMU0')))),
                 # The 3D core itself (driver package f6gfx), form of Qualcomm's table for the SM8550 without its screen and video entries: qcom,kgsl-3d0@3d00000 up to and with
                 # cx_misc (0x3D00000 - 0x3D9F000: core, RSCC, GMU, clocks; the memory unit behind it is MMU1), interrupt SPI 300 = GSIV 332 level, gmu_pdc 0xB280000. No LPAC
                 # interrupt (301): this chip has no such part. No _CLS, otherwise the basic display driver takes it before our package is there. RESI names the entries of _CRS in order
                 # With --panels an id of its own: the driver package with the screen part (f6gfx_scr) crashes when the screen's entries are missing, so it must not start on a firmware
                 # without them, and the other package not here.
                 # QCOM8635 (F6WA000C up to image panel5): Qualcomm's libraries for Vulkan and OpenCL only take a graphics device of the maker QCOM (libgsluser.dll, Windows' device IDs and
                 # DXGI's maker number). The number is our chip's name; not 0C36 / 0D17 of the laptops, otherwise Windows Update offers the laptop driver
                 # The screen comes first, as in Qualcomm's tables: one range for the whole screen part (mdss@ae00000, with its clocks at 0xAF00000 and its RSCC at 0xAF20000;
                 # the driver finds the parts inside by itself, overlapping entries would be refused), interrupt SPI 83 = GSIV 115, and the memory unit of the screen
                 dev('GPU0', name('_HID', string('QCOM8635' if panel else 'F6WA000B')), name('_UID', ZERO), name('_CCA', ZERO), name('_DEP', package(*(path('\\_SB.' + d) for d in (('MMU0', 'IMM0') if panel else ()) + ('MMU1', 'IMM1', 'PEP0', 'PILC')))),
                     name('_CRS', buf((fixed(0xAE00000, 0x200000) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 32 + 83) if panel else b'') + fixed(0x3D00000, 0x9F000) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 32 + 300) + fixed(0xB280000, 0x10000) + b'\x79\x00')),
                     method('RESI', package(num(3), ZERO, *(package(string('RESOURCE'), string(n), string('DISPLAY')) for n in (('MDP_REGS', 'VSYNC_INTERRUPT') if panel else ())),
                                            *(package(string('RESOURCE'), string(n), string('GRAPHICS')) for n in ('GFX_REGS', 'GFX_INTERRUPT', 'GPU_PDC_REGS')))),
                     panel_methods(panel) if panel else b'',
                     method('CHDV', package(ZERO))),   # child devices: none (Qualcomm hangs the laptop's camera there); the driver does not start without the entry
                 # The video unit, qcom,vidc@aa00000 with its interrupt SPI 174 = GSIV 206, for our own driver f6vid (Qualcomm's Windows engine inside the graphics driver does not
                 # fit the phone's video firmware). On images without this entry the driver simply does not start
                 dev('VID0', name('_HID', string('F6WA000D')), name('_UID', ZERO), name('_CCA', ZERO), name('_DEP', package(*(path('\\_SB.' + d) for d in ('MMU0', 'IMM0', 'PEP0', 'PILC')))),
                     name('_CRS', buf(fixed(0xAA00000, 0xF0000) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 32 + 174) + b'\x79\x00'))) if panel else b'')
    aml += scope('\\_SB', *(zone(z[0], i, *z[2:]) for i, z in enumerate(ZONES) if not z[2]))
    # Memory routing table: only this one entry, "\_SB.GPU0" with 48 address bits, which Qualcomm's driver insists on (the SM8550 has the same value). No memory units in it: Windows
    # must not take them over (both belong to f6smmu, unit 0 only for the screen), and no other device is mentioned, so nothing changes for them
    node = struct.pack('<BHBIII', 1, 0x40, 0, 0, 0, 0) + struct.pack('<I', 0) + struct.pack('<IBHB', 0, 0, 0, 0) + bytes([0x30]) + b'\\_SB.GPU0\0'
    io = bytearray(b'IORT' + struct.pack('<IBB', 0x30 + 0x40, 0, 0) + b'F6WOA ' + b'F6IORT  ' + struct.pack('<I', 1) + b'F6WA' + struct.pack('<I', 1) + struct.pack('<III', 1, 0x30, 0) + node.ljust(0x40, b'\0'))
    need(len(io) == 0x70 and io[0x30 + 0x1C] == 0x30 and io[0x30 + 0x1D:].startswith(b'\\_SB.GPU0\0'), 'IORT form'); io[9] = -sum(io) & 255
    open(sys.argv[2].replace('F6TYPEC', 'F6IORT'), 'wb').write(io); print('IORT: 1 entry, \\_SB.GPU0')
aml += scope('\\_SB', dev('PMGL', name('_HID', string('F6WA0007')), name('_UID', ZERO),
                          name('_DEP', package(path('\\_SB.GLNK'))) if glink else name('_CRS', buf(fixed(0x81D00000, 0x200000) + bell)), dev('CON0', name('_ADR', ZERO), port)))
aml += scope('\\_SB.URS0', name('_DEP', package(path('\\_SB.PMGL'))))
aml += scope('\\_SB.URS0.USB0', dev('RHUB', name('_ADR', ZERO), dev('PRT1', name('_ADR', ONE), port)))
# Sleep states of the cores (--idle). Numbers from the phone's own device tree, /idle-states: PSCI value, entry, exit and minimum time in us.
# Form as in Qualcomm's tables for the SM8350 (Lahaina): C1 = plain wait, C3 = core off, C4 = core and its supply off. Wake-up time = exit.
# (With entry + exit, as Linux counts, cores 3-7 get 1500 us and more; measured, Windows then never uses the states there, it stops at about 1300 us.) Architecture flag 1: the core loses its registers, the interrupt controller does not.
reg = lambda space, bits, access, addr: buf(b'\x82\x0c\x00' + bytes([space, bits, 0, access]) + struct.pack('<Q', addr) + b'\x79\x00')
NOREG = reg(0, 0, 0, 0)
IDLE = [('KryoSilver', range(0, 3), (0x40000003, 250, 900, 3200), (0x40000004, 550, 750, 6700)),
        ('KryoGold', range(3, 7), (0x40000003, 400, 1100, 4011), (0x40000004, 550, 1050, 7951)),
        ('KryoPrime', range(7, 8), (0x40000003, 450, 1200, 6230), (0x40000004, 500, 1350, 7480))]
# States shared by all cores, from the device tree: value, minimum and exit time in us, our name (f6pep looks for Chip.F1). E3 is Android's cx-ret: the chip's main
# supply goes to its holding level; F1 is llcc-off: the shared cache sleeps too. The order is what f6pep goes by: first the one of the cores alone, then those of
# the whole chip. f6pep gets supplies, clocks and the wake-up line ready for them; with one that does not know them (before 1.0.8635.60) nothing of it goes down
SHARED = [(0x40, 9144, 2350, 'L3Cluster.D4'), (0x1340, 8550, 2801, 'Chip.E3'), (0xB340, 10150, 4400, 'Chip.F1')]
if '--idle' in sys.argv:
    state = lambda least, wake, lost, psci, n: package(num(least), num(wake), ONE, num(lost), ZERO, num(len(SHARED) if cluster and psci == 0x40000004 else 0), reg(0x7f, 32, 3, psci), NOREG, NOREG, string(n))
    for core, cpus, *deep in IDLE:
        for i, c in enumerate(cpus):
            states = [state(0, 0, 0, 0xFFFFFFFF, f'{core}{i}.C1')] + [state(least, out, 1, psci, f'{core}{i}.C{3 + k}') for k, (psci, _, out, least) in enumerate(deep)]
            aml += scope(CPU(c), name('_LPI', package(ZERO, ZERO, num(len(states)), *states)))
    if cluster:
        # States shared by all cores. Android has one group for all eight ("cluster-pd" and its "system-pd"). Windows adds up the last core's value + this one +
        # the container's level: 0x40000004 + 0x40 + 0x01000000 = 0x41000044, Android's value. Same form as Qualcomm's table for the SM8350. Possible only
        # while every core is in C4 (field "parent state" of the cores = how many of these it allows). Android programs no wake-up timer for them either.
        need([0x40000004 + v + 0x01000000 for v, *_ in SHARED] == [0x41000044, 0x41001344, 0x4100B344], 'sum of the shared states')
        aml += scope('\\_SB.SYSM', name('_LPI', package(ZERO, num(0x01000000), num(len(SHARED)), *[package(num(least), num(out), ONE, ZERO, ZERO, ZERO, num(v), NOREG, NOREG, string(n)) for v, least, out, n in SHARED])))
        PEPLPI = uuid.UUID('8d5ca34c-ae83-4a2a-9dd1-a74ffead548b').bytes_le      # function 1: the driver reports ready for shared states (acpi_lpi_init)
        aml += scope('\\_SB.PEP0', b'\x14' + pkg(path('_DSM') + b'\x04' + when(same(b'\x68', buf(PEPLPI)), when(same(b'\x6a', ZERO), give(num(3))), when(same(b'\x6a', ONE), give(ONE))) + give(ZERO)))
        # the eight processor devices stand one after the other directly in \_SB: put them into one container, change nothing else
        def plen(p):
            n = dsdt[p] >> 6
            return (dsdt[p] & 63, p + 1) if not n else ((dsdt[p] & 15) | sum(dsdt[p + 1 + k] << 4 + 8 * k for k in range(n)), p + 1 + n)
        need(dsdt[36] == 0x10, 'DSDT does not start with a scope'); l, q = plen(37); end = 37 + l; need(dsdt[q:q + 4] == b'_SB_', 'first scope is not \\_SB')
        first = p = dsdt.find(b'CPU0') - 4; need(dsdt.count(b'CPU') == 8, 'number of processor names')
        while dsdt[p:p + 2] != b'\x5b\x82': p += 1
        first = p
        for c in range(8): need(dsdt[p:p + 2] == b'\x5b\x82', f'CPU{c} place'); l, q = plen(p + 2); need(dsdt[q:q + 4] == b'CPU%d' % c, f'CPU{c} name'); p += 2 + l
        need(p < end, 'processors outside \\_SB'); box = dev('SYSM', name('_HID', string('ACPI0010')), name('_UID', num(0x100000)), dsdt[first:p])
        # SOSI: address of the chip data block, filled in at every boot by our AcpiTableUpdateLib. Qualcomm's drivers search the DSDT itself for the name
        # (in steps of 4 KB: without it they read past the end of a short table, blue screen 0x50). Until then a value that cannot be mapped
        q = plen(37)[1]; sosi = b'\x08SOSI\x0e' + struct.pack('<Q', 0xFFFFFFFFFFFF0000) if gpu else b''
        if panel: sosi += b'\x08PNLT\x0e' + struct.pack('<Q', 0xFF)      # kind of screen, the place in PANELS; 0xFF = unknown
        body = b'\x10' + pkg(dsdt[q:q + 4] + sosi + dsdt[q + 4:first] + box + dsdt[p:end]) + dsdt[end:]
        d = bytearray(dsdt[:36] + body); struct.pack_into('<I', d, 4, len(d)); d[9] = 0; d[9] = -sum(d) & 255; open(cluster, 'wb').write(d); print(f'DSDT: 8 cores put into \\_SB.SYSM, {len(dsdt)} -> {len(d)} bytes')
    sys.argv.remove('--idle')
    # Timer table: the phone's device tree says of the cores' timers that they keep running in every state ("always-on"); Qualcomm's own table for
    # the SM8550 has that mark too, upstream's for our chip does not
    g = bytearray(open(sys.argv.pop(), 'rb').read()); gout = sys.argv.pop()
    need(g[:4] == b'GTDT' and struct.unpack_from('<I', g, 4)[0] == len(g) == 156 and sum(g) & 255 == 0, 'GTDT damaged')
    need([struct.unpack_from('<II', g, 0x30 + 8 * k) for k in range(4)] == [(29, 0), (30, 0), (27, 0), (28, 0)], 'GTDT timers are not the known ones')
    for k in range(4): struct.pack_into('<I', g, 0x34 + 8 * k, 4)
    g[9] = 0; g[9] = -sum(g) & 255; open(gout, 'wb').write(g); print('GTDT: 4 core timers marked always-on')
t = bytearray(b'SSDT' +struct.pack('<IBB', 36 + len(aml), 2, 0) + b'F6WOA ' + b'F6TYPEC ' + struct.pack('<I', 1) + b'F6WA' + struct.pack('<I', 1) + aml)
t[9] = -sum(t) & 255
open(sys.argv[2], 'wb').write(t)
if len(sys.argv) > 3:
    a = b''.join(map(aeob, POWER)); open(sys.argv[3], 'wb').write(b'AeoB' + struct.pack('<II', 12 + len(a), len(POWER)) + a)

# read it back with an independent small parser and print it
b = open(sys.argv[2], 'rb').read()
need(sum(b) & 255 == 0 and struct.unpack_from('<I', b, 4)[0] == len(b), 'checksum')


def rlen(p):
    n = b[p] >> 6
    return (b[p] & 63, p + 1) if not n else ((b[p] & 15) | sum(b[p + 1 + k] << 4 + 8 * k for k in range(n)), p + 1 + n)


def rname(p):
    r = ''
    if b[p] == 0x5c: r = '\\'; p += 1
    n = 1
    if b[p] == 0x2e: n = 2; p += 1
    elif b[p] == 0x2f: n = b[p + 1]; p += 2
    s = [b[p + 4 * k:p + 4 * k + 4].decode() for k in range(n)]
    need(all(c.isalnum() or c == '_' for x in s for c in x), f'name at {p}')
    return r + '.'.join(s), p + 4 * n


def val(p):
    o = b[p]
    if o < 2: return str(o), p + 1
    if o in (0x0a, 0x0b, 0x0c): n = {0x0a: 1, 0x0b: 2, 0x0c: 4}[o]; return str(int.from_bytes(b[p + 1:p + 1 + n], 'little')), p + 1 + n
    if o == 0x0d: e = b.index(0, p); return repr(b[p + 1:e].decode()), e + 1
    if o == 0x11: l, q = rlen(p + 1); w = {0x0a: 1, 0x0b: 2}[b[q]]; need(int.from_bytes(b[q + 1:q + 1 + w], 'little') == p + l - q - w, 'buffer'); x = b[q + 1 + w:p + 1 + l]; return 'Buffer ' + (x.hex() if len(x) < 0x200 else f'of {len(x)} bytes: {x[:40]}'), p + 1 + l
    if 0x68 <= o <= 0x6e: return f'Arg{o - 0x68}', p + 1
    if 0x60 <= o <= 0x67: return f'Local{o - 0x60}', p + 1
    if o in (0x87, 0x92): a, q = val(p + 1); return {0x87: 'SizeOf', 0x92: 'not '}[o] + f'({a})', q
    if o in (0x94, 0x95): a, q = val(p + 1); c, q = val(q); return f'({a} {"><"[o - 0x94]} {c})', q
    if o in (0x72, 0x74, 0x77, 0x7a, 0x7b, 0x88):
        a, q = val(p + 1); c, q = val(q); t, q = val(q); r = f'{a}[{c}]' if o == 0x88 else f'({a} {({0x72: "+", 0x74: "-", 0x77: "*", 0x7a: ">>", 0x7b: "&"})[o]} {c})'; return r + (f' -> {t}' if t != '0' else ''), q
    if o == 0x78: a, q = val(p + 1); c, q = val(q); r, q = val(q); t, q = val(q); return f'({a} / {c}) -> {t}', q
    if o == 0x93: a, q = val(p + 1); c, q = val(q); return f'{a} == {c}', q
    if o == 0x12:
        l, q = rlen(p + 1); e = p + 1 + l; n = b[q]; q += 1; r = []
        while q < e: v, q = val(q); r.append(v)
        need(q == e and len(r) == n, 'package'); return '{' + ', '.join(r) + '}', e
    return rname(p)


def show(p, end, ind):
    while p < end:
        if b[p] == 0x08: n, q = rname(p + 1); v, p = val(q); print(ind + f'{n} = {v}')
        elif b[p] == 0x14:
            l, q = rlen(p + 1); e = p + 1 + l; n, q = rname(q); print(ind + f'{n}() with {b[q]} arguments'); show(q + 1, e, ind + '   '); p = e
        elif b[p] == 0xa4: v, p = val(p + 1); print(ind + f'return {v}')
        elif b[p] == 0x70: v, q = val(p + 1); t, p = val(q); print(ind + f'{t} = {v}')
        elif b[p] in (0x74, 0x78): v, p = val(p); print(ind + v)
        elif b[p:p + 2] == b'\x5b\x13': s, q = val(p + 2); i, q = val(q); l, q = val(q); n, p = rname(q); print(ind + f'{n} = bits of {s} from {i}, number {l}')
        elif b[p] == 0xa0: l, q = rlen(p + 1); e = p + 1 + l; v, q = val(q); print(ind + f'if {v}'); show(q, e, ind + '   '); p = e
        elif b[p:p + 2] == b'\x5b\x84':
            l, q = rlen(p + 2); e = p + 2 + l; n, q = rname(q); print(ind + f'PowerResource {n} level {b[q]} order {b[q + 1] | b[q + 2] << 8}'); show(q + 3, e, ind + '   '); p = e
        elif b[p] == 0x10 or b[p:p + 2] in (b'\x5b\x82', b'\x5b\x85'):
            k = 1 if b[p] == 0x10 else 2; l, q = rlen(p + k); e = p + k + l; n, q = rname(q); print(ind + ('Scope ' if k == 1 else 'Device ' if b[p + 1] == 0x82 else 'ThermalZone ') + n); show(q, e, ind + '   '); p = e
        else: sys.exit(f'STOP: byte {b[p]:#x} at {p}')
    need(p == end, 'length')


show(36, len(b), '')
print(len(b), 'bytes, checksum ok')
