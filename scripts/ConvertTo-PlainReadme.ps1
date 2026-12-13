# Turns the mod's README.md into the plain-text README.txt shipped in the release zip.
# Handles what that README uses: headings, paragraphs, - and 1. lists, ``` code blocks, | tables,
# **bold**, `code` and [links](...). Writes ASCII text with CRLF line endings and no byte-order mark.
param(
    [Parameter(Mandatory = $true)][string]$Path,
    [Parameter(Mandatory = $true)][string]$Destination,
    [int]$Width = 78
)

$ErrorActionPreference = 'Stop'

function Format-Inline([string]$text, [switch]$Bare) {
    $text = [regex]::Replace($text, '\[([^\]]+)\]\(#[^)]*\)', '$1')        # in-page link: keep the words
    $text = [regex]::Replace($text, '\[([^\]]+)\]\(([^)]+)\)', '$1 ($2)')  # web link: words (url)
    $text = [regex]::Replace($text, '\*\*([^*]+)\*\*', '$1')
    if ($Bare) {
        $text = [regex]::Replace($text, '`([^`]*)`', '$1')
    } else {
        $text = [regex]::Replace($text, '`([^`]*)`', '"$1"')
    }
    return $text
}

function Add-Wrapped($out, [string]$text, [string]$first, [string]$rest) {
    $line = $first
    $fresh = $true
    foreach ($word in ($text -split ' +' | Where-Object { $_ -ne '' })) {
        if ($fresh) {
            $line += $word
            $fresh = $false
        } elseif (($line.Length + 1 + $word.Length) -gt $Width) {
            $out.Add($line)
            $line = $rest + $word
        } else {
            $line += ' ' + $word
        }
    }
    $out.Add($line)
}

function Split-Row([string]$row) {
    $cells = $row.Trim().Trim('|') -split '\|'
    return , @($cells | ForEach-Object { $_.Trim() })
}

$source = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $Path)) -replace "`r`n", "`n"
$lines = $source -split "`n"
$out = New-Object System.Collections.Generic.List[string]
$inCode = $false
$i = 0
while ($i -lt $lines.Count) {
    $line = $lines[$i].TrimEnd()
    if ($line -match '^```') {
        $inCode = -not $inCode
        $i++
        continue
    }
    if ($inCode) {
        $out.Add('    ' + $line)
        $i++
        continue
    }
    if ($line -eq '') {
        if ($out.Count -gt 0 -and $out[$out.Count - 1] -ne '') { $out.Add('') }
        $i++
        continue
    }
    if ($line -match '^(#+)\s+(.*)$') {
        $title = Format-Inline $Matches[2] -Bare
        $rule = @{ 1 = '='; 2 = '-' }[$Matches[1].Length]
        if (-not $rule) { $rule = '~' }
        if ($out.Count -gt 0 -and $out[$out.Count - 1] -ne '') { $out.Add('') }
        $out.Add($title)
        $out.Add($rule * $title.Length)
        $i++
        continue
    }
    if ($line -match '^\|') {
        $block = @()
        while ($i -lt $lines.Count -and $lines[$i].TrimEnd() -match '^\|') {
            $block += $lines[$i].TrimEnd()
            $i++
        }
        $header = Split-Row $block[0]
        $rows = @($block | Select-Object -Skip 2)   # skip the header and the | --- | line
        for ($r = 0; $r -lt $rows.Count; $r++) {
            $cells = Split-Row $rows[$r]
            $term = Format-Inline $cells[0] -Bare
            for ($c = 1; $c -lt $cells.Count - 1; $c++) {
                $term += ' (' + (Format-Inline $header[$c] -Bare) + ': ' + (Format-Inline $cells[$c] -Bare) + ')'
            }
            Add-Wrapped $out $term '  ' '  '
            Add-Wrapped $out (Format-Inline $cells[$cells.Count - 1]) '      ' '      '
            if ($r -lt $rows.Count - 1) { $out.Add('') }
        }
        continue
    }
    if ($line -match '^- (.*)$') {
        Add-Wrapped $out (Format-Inline $Matches[1]) '- ' '  '
    } elseif ($line -match '^(\d+)\. (.*)$') {
        $mark = $Matches[1] + '. '
        Add-Wrapped $out (Format-Inline $Matches[2]) $mark (' ' * $mark.Length)
    } else {
        Add-Wrapped $out (Format-Inline $line) '' ''
    }
    $i++
}
while ($out.Count -gt 0 -and $out[$out.Count - 1] -eq '') { $out.RemoveAt($out.Count - 1) }

$text = ($out -join "`r`n") + "`r`n"
if ($text -match '[^\x00-\x7F]') {
    throw "README has characters outside ASCII; README.txt must stay plain ASCII"
}
[IO.File]::WriteAllText($Destination, $text, (New-Object Text.UTF8Encoding $false))
