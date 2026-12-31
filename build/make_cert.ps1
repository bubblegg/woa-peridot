# Makes your own certificate for signing the drivers (once). Windows on the phone trusts only this one, through f6_test.cer, which the kit brings along.
# The private key stays in your Windows certificate store and cannot be exported. Whoever had it could sign drivers your phone trusts, so never share it.
$ErrorActionPreference = 'Stop'; $d = Join-Path (Split-Path $PSScriptRoot) 'work\signing'
# It must be valid from long ago: right after its first start the phone's clock says 2024, and a certificate "from the future" is refused
$start = Get-Date '2015-01-01'
if (Test-Path "$d\thumbprint.txt") {
    $old = New-Object Security.Cryptography.X509Certificates.X509Certificate2 "$d\f6_test.cer"; if ($old.NotBefore -lt (Get-Date '2016-01-01')) { "You already have a certificate ($d)."; exit 0 }
    'Your certificate starts too late for the phone, making a new one.'; $o = "Cert:\CurrentUser\My\$($old.Thumbprint)"; if ($old.Subject -eq 'CN=F6 WoA test signing' -and (Test-Path $o)) { Remove-Item $o }
}
New-Item -ItemType Directory -Force $d | Out-Null
$c = New-SelfSignedCertificate -Type Custom -Subject 'CN=F6 WoA test signing' -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -KeyExportPolicy NonExportable `
    -NotBefore $start -NotAfter (Get-Date).AddYears(10) -CertStoreLocation Cert:\CurrentUser\My -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
Export-Certificate -Cert $c -FilePath "$d\f6_test.cer" | Out-Null; [IO.File]::WriteAllText("$d\thumbprint.txt", $c.Thumbprint); "Certificate made: $($c.Thumbprint)"