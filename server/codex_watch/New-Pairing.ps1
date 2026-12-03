#Requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[a-zA-Z0-9.-]+$')]
    [string]$Address,

    [ValidateRange(1, 65535)]
    [int]$Port = 8745,

    [string]$StateDir = (Join-Path $env:LOCALAPPDATA 'Hosino/CodexWatch'),

    [string]$WatchFile
)

$ErrorActionPreference = 'Stop'
$statePath = [IO.Path]::GetFullPath($StateDir)
$pairPath = Join-Path $statePath 'codex-watch.json'
$certPath = Join-Path $statePath 'bridge-cert.pem'
$keyPath = Join-Path $statePath 'bridge-key.pem'
$newPairing = !(Test-Path -LiteralPath $pairPath)
if ($newPairing) {
    if ((Test-Path -LiteralPath $statePath) -and (Get-ChildItem -Force -LiteralPath $statePath)) {
        throw '该目录已有资料。请使用空的私有目录。'
    }
    New-Item -ItemType Directory -Path $statePath -Force | Out-Null
    if ($IsWindows) {
        $currentUser = [Security.Principal.WindowsIdentity]::GetCurrent().User
        $group = [Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
        $acl = Get-Acl -LiteralPath $statePath
        $acl.SetAccessRuleProtection($true, $false)
        foreach ($rule in @($acl.Access)) { $null = $acl.RemoveAccessRuleAll($rule) }
        $access = [Security.AccessControl.FileSystemAccessRule]::new(
            $currentUser, 'FullControl', $group, 'None', 'Allow'
        )
        $acl.AddAccessRule($access)
        Set-Acl -LiteralPath $statePath -AclObject $acl
    } else {
        [IO.File]::SetUnixFileMode($statePath, [IO.UnixFileMode]'UserRead,UserWrite,UserExecute')
    }

    $rsa = [Security.Cryptography.RSA]::Create(2048)
    try {
        $req = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
            "CN=$Address", $rsa, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.RSASignaturePadding]::Pkcs1
        )
        $names = [Security.Cryptography.X509Certificates.SubjectAlternativeNameBuilder]::new()
        $parsedIp = $null
        if ([Net.IPAddress]::TryParse($Address, [ref]$parsedIp)) {
            $names.AddIpAddress($parsedIp)
        }
        $names.AddDnsName($Address)
        $req.CertificateExtensions.Add($names.Build())
        $req.CertificateExtensions.Add(
            [Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new(
                $true, $true, 0, $true
            )
        )
        $usage = [Security.Cryptography.X509Certificates.X509KeyUsageFlags]'DigitalSignature,KeyEncipherment,KeyCertSign'
        $req.CertificateExtensions.Add(
            [Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new($usage, $true)
        )
        $now = [DateTimeOffset]::UtcNow
        $cert = $req.CreateSelfSigned($now.AddDays(-1), $now.AddYears(1))
        try {
            $certPem = $cert.ExportCertificatePem()
            $keyPem = $rsa.ExportPkcs8PrivateKeyPem()
            [IO.File]::WriteAllText($certPath, $certPem)
            [IO.File]::WriteAllText($keyPath, $keyPem)
        } finally {
            $cert.Dispose()
        }
    } finally {
        $rsa.Dispose()
    }
    $pairing = [ordered]@{
        url = "https://${Address}:$Port"
        token = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32)).ToLowerInvariant()
        caPem = $certPem
    }
    [IO.File]::WriteAllText($pairPath, ($pairing | ConvertTo-Json -Compress))
} else {
    $pairing = Get-Content -LiteralPath $pairPath -Raw | ConvertFrom-Json
    if ($pairing.url -ne "https://${Address}:$Port") {
        throw '配对端地址已改变，请用另一私有目录重新生成证书。'
    }
}

if ($WatchFile) {
    Copy-Item -LiteralPath $pairPath -Destination $WatchFile
}
Write-Output "配对文件位于 $pairPath"
