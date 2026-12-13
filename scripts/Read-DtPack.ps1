# Read-only reader for Dirt Town data.pack (format from DirtTownModLoader tools/dt_files.py, version 1).
param(
    [string]$Pack = 'C:\Program Files (x86)\Steam\steamapps\common\Dirt Town\data.pack',
    [string]$List = '',
    [string[]]$Get = @(),
    [string]$Out = (Join-Path $env:TEMP "dt-pack-out")
)
$ErrorActionPreference = 'Stop'
$key = [byte[]] -split ('13d27a8adf022f76cac10a0a53bec444b6d5165d27bff9685ee55d3fecd6f75a' -replace '..', '0x$& ')

function Unmask-Bytes([byte[]]$buf, [long]$off) {
    $k = [int]($off % 32)
    for ($i = 0; $i -lt $buf.Length; $i++) { $buf[$i] = $buf[$i] -bxor $key[($k + $i) % 32] }
    return , $buf
}
function Read-At([IO.FileStream]$f, [long]$off, [long]$len) {
    $f.Position = $off
    $b = New-Object byte[] $len
    $got = 0
    while ($got -lt $len) { $n = $f.Read($b, $got, $len - $got); if ($n -le 0) { throw 'short read' }; $got += $n }
    return , (Unmask-Bytes $b $off)
}

$f = [IO.File]::OpenRead($Pack)
try {
    $f.Position = 0
    $magic = New-Object byte[] 4; [void]$f.Read($magic, 0, 4)
    if ([Text.Encoding]::ASCII.GetString($magic) -ne 'DIGP') { throw 'not a data.pack' }
    $h = Read-At $f 4 20
    $ver = [BitConverter]::ToUInt32($h, 0)
    if ($ver -ne 1) { throw "unknown version $ver" }
    $indexOff = [BitConverter]::ToInt64($h, 4)
    $indexLen = [BitConverter]::ToInt64($h, 12)
    $b = Read-At $f $indexOff $indexLen
    $count = [BitConverter]::ToUInt32($b, 0); $q = 4
    $files = @{}
    for ($i = 0; $i -lt $count; $i++) {
        $n = [BitConverter]::ToUInt16($b, $q); $q += 2
        $name = [Text.Encoding]::UTF8.GetString($b, $q, $n).Replace('\', '/'); $q += $n
        $packed = $b[$q]; $q += 1
        $off = [BitConverter]::ToInt64($b, $q); $raw = [BitConverter]::ToInt64($b, $q + 8); $stored = [BitConverter]::ToInt64($b, $q + 16); $q += 24
        $files[$name.ToLower()] = @($name, $packed, $off, $raw, $stored)
    }
    if ($List) { $files.Keys | Where-Object { $_ -like "*$($List.ToLower())*" } | Sort-Object }
    foreach ($g in $Get) {
        $e = $files[$g.ToLower()]
        if (-not $e) { Write-Output "missing: $g"; continue }
        $d = Read-At $f $e[2] $e[4]
        if ($e[1]) {
            $ms = New-Object IO.MemoryStream(, $d)
            $ds = New-Object IO.Compression.DeflateStream($ms, [IO.Compression.CompressionMode]::Decompress)
            $o = New-Object IO.MemoryStream; $ds.CopyTo($o); $d = $o.ToArray()
        }
        if ($d.Length -ne $e[3]) { throw "$g size $($d.Length) expected $($e[3])" }
        $dest = Join-Path $Out ($e[0] -replace '/', '\')
        New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
        [IO.File]::WriteAllBytes($dest, $d)
        Write-Output "wrote $dest ($($d.Length) bytes)"
    }
} finally { $f.Dispose() }
