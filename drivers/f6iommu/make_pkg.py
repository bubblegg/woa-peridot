r"""Settings for Qualcomm's layer above the memory unit driver (qciommu.sys, unchanged and with Qualcomm's own signature), only for the graphics chip and the screen.

The graphics driver does not talk to the memory unit driver (f6smmu) but to this one. It is software only, no registers, no interrupt. Its device
number (_UID) is the number of the memory unit; unit 1 is the graphics one, unit 0 that of all other devices. Without "Guid" for its unit it does not start. Those settings come in
Qualcomm's extension package qciommuext8380.inf, which only binds to their laptops, so both are put together here:
  - of unit 0 only the screen's client 0 with its open streams (00030000) and the video unit's client 4 with its five groups stay, as in f6smmu; its protected group 000A0000 needs stream 1C01, which f6smmu
    does not make yet. MdpAridFromIORTData is left out: without it the driver takes 00030000 (rva 29108), the laptop's value
  - stream groups of unit 1: the laptop's six become the three this chip has: 0x03030000 graphics, 0x03030060 GMU, 0x030A0000 protected. Not here:
    0x03030020 LPAC, 0x03030040 eCP, 0x03030080 test unit (see f6smmu\make_pkg.py)
usage: python -I make_pkg.py <folder with qciommu and qciommuext8380> <out dir>"""
import re, shutil, sys

src, out = sys.argv[1:3]
def text(p):
    raw = open(p, 'rb').read(); return raw.decode('utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin1').replace('\r\n', '\n')
s, ext = text(src + '/qciommu/qciommu.inf'), text(src + '/qciommuext8380/qciommuext8380.inf')
def sub(a, b):
    global s
    n = len(re.findall(a, s, re.M)); assert n == 1, (a, n); s = re.sub(a, lambda m: b, s, flags=re.M)

keep = []
for l in ext.split('\n'):
    if not re.match(r'\s*HKR\s*,', l) or 'MdpAridFromIORTData' in l: continue
    l = l.strip()
    if r'Parameters\0\CTXI' in l:
        head, vals = l.split('%REG_BINARY%,'); v = [int(x, 16) for x in vals.split(',')]; assert v[0] == len(v) - 1 and 0 in v[1:] and 4 in v[1:]; l = head + '%REG_BINARY%,0x02,0x00,0x04'   # two clients: screen, video
    if r'Parameters\0\S1AG' in l:
        head, vals = l.split('%REG_BINARY%,'); v = [int(x, 16) for x in vals.split(',')]; g = [v[i:i + 5] for i in range(0, len(v), 5)]; assert v[:5] == [0, 3, 0, 0, 2] and v[5:7] == [0, 10] and [x[1:] for x in g if x[0] == 4] == [[3, 0, 0, 1], [3, 0, 0x20, 1], [9, 0, 0, 2], [10, 0, 0, 1], [11, 0, 0, 1]]
        l = head + '%REG_BINARY%,' + ','.join(f'0x{x:02X}' for y in [v[:5]] + [x for x in g if x[0] == 4] for x in y)
    keep.append(l)
k = next(i for i, l in enumerate(keep) if r'Parameters\1\S1AG' in l); head, vals = keep[k].split('%REG_BINARY%,'); v = [int(x, 16) for x in vals.split(',')]
groups = [v[i:i + 5] for i in range(0, len(v), 5)]
assert [bytes(g[:4]).hex() for g in groups] == ['03030000', '03030020', '03030040', '03030060', '03030080', '030a0000'] and all(g[4] == 1 for g in groups), groups
keep[k] = head + '%REG_BINARY%,' + ','.join(f'0x{x:02X}' for g in groups if bytes(g[:4]).hex() in ('03030000', '03030060', '030a0000') for x in g)
assert len(keep) == 15, keep   # 3 for the driver, 4 + 2 for each unit

sub(r'^CatalogFile\s*=.*$', 'CatalogFile=f6iommu.cat'); sub(r'^DriverVer\s*=.*$', 'DriverVer = 12/26/2026,1.0.4458.2603')
sub(r'^QC\s*=\s*"Qualcomm Inc\."\s*$', 'QC="F6 WoA (driver by Qualcomm)"')
assert '[IOMMU_Device.NT.HW]' not in s
sub(r'^\[IOMMU_Device\.NT\.Services\]\s*$', '[IOMMU_Device.NT.HW]\nAddReg=F6_Units\n\n[F6_Units]\n' + '\n'.join(keep) + '\n\n[IOMMU_Device.NT.Services]')
open(out + '/f6iommu.inf', 'w', encoding='latin1', newline='\r\n').write('; Poco F6: made by drivers\\f6iommu\\make_pkg.py from qciommu.inf and qciommuext8380.inf, unit 1 (graphics) and of unit 0 only the screen and the video unit\n' + s)
shutil.copyfile(src + '/qciommu/qciommu.sys', out + '/qciommu.sys'); print('\n'.join(keep))
