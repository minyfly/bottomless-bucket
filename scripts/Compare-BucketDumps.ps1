# Counts bucket-tagged grains in two Dirt Town debug dumps (the zips the game writes on F8 or Debug dump in the esc menu)
# and prints the difference: .\scripts\Compare-BucketDumps.ps1 -Before <dump.zip> -After <dump.zip>
param(
    [string]$Before,
    [string]$After
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Read-BucketCapture([string]$Path) {
    $archive = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        $stateEntry = $archive.GetEntry('state.txt')
        $grainsEntry = $archive.GetEntry('grains.csv')
        if ($null -eq $stateEntry -or $null -eq $grainsEntry) {
            throw "Capture must contain state.txt and grains.csv: $Path"
        }

        $reader = [IO.StreamReader]::new($stateEntry.Open())
        try {
            $state = $reader.ReadToEnd()
        } finally {
            $reader.Dispose()
        }

        $machines = [regex]::Matches(
            $state, '(?ms)^\[machine \d+ large_loader_bucket\]\r?\n(?<body>.*?)(?=^\[|\z)'
        )
        if ($machines.Count -ne 1) {
            throw "Expected one stock large-loader bucket, found $($machines.Count): $Path"
        }
        $mapping = [regex]::Match($machines[0].Groups['body'].Value, '(?m)^container (\d+)\s*$')
        if (-not $mapping.Success) {
            throw "The stock bucket has no container mapping: $Path"
        }
        $container = $mapping.Groups[1].Value

        $reader = [IO.StreamReader]::new($grainsEntry.Open())
        try {
            $csv = $reader.ReadToEnd()
        } finally {
            $reader.Dispose()
        }
        if (($csv -split '\r?\n', 2)[0] -notmatch '(?:^|,)container(?:,|$)') {
            throw "The grain data has no container column: $Path"
        }

        $inBucket = 0
        $uncontained = 0
        foreach ($grain in ($csv | ConvertFrom-Csv)) {
            if ($grain.container -eq $container) {
                $inBucket++
            } elseif ($grain.container -eq '-1') {
                $uncontained++
            }
        }

        [pscustomobject]@{
            Capture = [IO.Path]::GetFileName($Path)
            BucketGrains = $inBucket
            UncontainedGrains = $uncontained
        }
    } finally {
        $archive.Dispose()
    }
}

if ([bool]$Before -ne [bool]$After) {
    throw 'Provide both -Before and -After, or omit both to compare the two latest stock debug ZIPs.'
}
if (-not $Before) {
    $gameData = Join-Path $env:APPDATA 'Dirt Town'
    $captures = @(Get-ChildItem -LiteralPath $gameData -Directory |
        ForEach-Object {
            $dumpFolder = Join-Path $_.FullName 'dumps'
            if (Test-Path -LiteralPath $dumpFolder -PathType Container) {
                Get-ChildItem -LiteralPath $dumpFolder -File -Filter 'mark_*.zip'
            }
        } | Sort-Object LastWriteTime, Name | Select-Object -Last 2)
    if ($captures.Count -lt 2) {
        throw 'Take two stock-game debug dumps before running the comparison.'
    }
    if ($captures[0].DirectoryName -ne $captures[1].DirectoryName) {
        throw 'The latest captures belong to different profiles. Pass the two ZIP paths explicitly.'
    }
    $Before = $captures[0].FullName
    $After = $captures[1].FullName
}

$beforeCounts = Read-BucketCapture (Resolve-Path -LiteralPath $Before).ProviderPath
$afterCounts = Read-BucketCapture (Resolve-Path -LiteralPath $After).ProviderPath
$beforeCounts
$afterCounts
[pscustomobject]@{
    Capture = 'Change (after minus before)'
    BucketGrains = $afterCounts.BucketGrains - $beforeCounts.BucketGrains
    UncontainedGrains = $afterCounts.UncontainedGrains - $beforeCounts.UncontainedGrains
}
