# Goes into the Python environment of the UEFI build. A Visual Studio without the Windows SDK cannot report its paths, and
# edk2toollib stops the build. Take exactly those values from F6_SDK_* (set by uefi\build_uefi.ps1) instead.
import os

_have = {k[7:]: v for k, v in os.environ.items() if k.upper().startswith('F6_SDK_')}
if _have:
    from edk2toollib.windows import locate_tools as _lt
    _query = _lt.QueryVcVariables

    def QueryVcVariables(keys, *a, **kw):
        fill = {k: _have[k.upper()] for k in keys if k.upper() in _have}
        r = _query([k for k in keys if k not in fill], *a, **kw)
        r.update(fill)
        return r

    _lt.QueryVcVariables = QueryVcVariables
