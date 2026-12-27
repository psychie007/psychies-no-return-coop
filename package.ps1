# Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
# Makes the two release zips in dist\ from this source tree:
#   Psychies-No-Return-Coop-<v>.zip          for players: winmm.dll + tlou2-coop.ini at the root, texts and licences in a folder
#   psychies-no-return-coop-<v>-source.zip   the source of that DLL (GPL-3.0 section 6), also the clean tree for GitHub
# The version is kPsyName in src\coop\version.hpp. Stops when a document or the DLL has another version, when the DLL is older
# than its source, and when something private is in anything it would pack. Your own private words (your name, your friends'
# names and Steam ids, your e-mail), one per line, go into private-strings.txt (gitignored, never packed).
#   .\package.ps1
param(
    [string]$Dll = (Join-Path $PSScriptRoot "build-ninja-release\bin\winmm.dll"),
    [string]$Out = (Join-Path $PSScriptRoot "dist")
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = $PSScriptRoot
$latin1 = [System.Text.Encoding]::GetEncoding(28591)

# --- what goes into the source zip: only this, so notes and local files can never slip in
$source = @("CMakeLists.txt", "CMakePresets.json", "local-config.cmake.example", ".gitattributes", ".gitignore",
    "README.md", "CHANGELOG.md", "LICENSE", "NOTICE", "NOTICE-PSYCHIES", "install.ps1", "uninstall.ps1", "package.ps1",
    "cmake\gen-winmm-forwarders.py", "psychies\CREDITS.md", "dist\INSTALL.txt", "dist\SOURCE.txt", "dist\tlou2-coop.ini")
foreach ($d in "src", "licenses", "psychies\tests", ".github") {
    $source += Get-ChildItem (Join-Path $root $d) -Recurse -File -Force | ForEach-Object { $_.FullName.Substring($root.Length + 1) }
}

# --- one version everywhere
if ((Get-Content (Join-Path $root "src\coop\version.hpp") -Raw) -notmatch 'kPsyName = "PNR ([0-9.]+)"') { throw "No release version (PNR <x.y>) in src\coop\version.hpp" }
$v = $Matches[1]
$dllInfo = Get-Item $Dll
$dllText = $latin1.GetString([System.IO.File]::ReadAllBytes($dllInfo.FullName))
if ($dllInfo.VersionInfo.ProductVersion -ne $v) { throw "winmm.dll says version '$($dllInfo.VersionInfo.ProductVersion)', the source says '$v' (src\loader\version.rc)" }
if ((Get-Content (Join-Path $root "src\coop\version.hpp") -Raw) -notmatch "kPsyBuild = `"PNR $v build (\d+)`"") { throw "No build number (PNR $v build <n>) in src\coop\version.hpp" }
if ($dllInfo.VersionInfo.FileVersion -ne "$v.0.$($Matches[1])") { throw "winmm.dll says file version '$($dllInfo.VersionInfo.FileVersion)', the source says build $($Matches[1]) (src\loader\version.rc)" }
if (-not $dllText.Contains("PNR $v`0")) { throw "winmm.dll was not built from this version.hpp (no 'PNR $v' in it)" }
$says = @{ "README.md" = "Psychies-No-Return-Coop-$v.zip"; "CHANGELOG.md" = "`n## $v "; "dist\INSTALL.txt" = "Psychies No Return Co-op $v`r`n"
    "dist\SOURCE.txt" = "psychies-no-return-coop-$v-source.zip" }
foreach ($f in $says.Keys) { if (-not [System.IO.File]::ReadAllText((Join-Path $root $f)).Contains($says[$f])) { throw "$f is not for version $v ('$($says[$f].Trim())' is missing)" } }
# shortcut: DLL = this source is checked by file time only; for a proof build the source zip and compare the SHA-256 (the build is reproducible)
foreach ($f in $source | Where-Object { $_ -match '^(src|CMakeLists)' }) {
    if ((Get-Item -Force (Join-Path $root $f)).LastWriteTime -gt $dllInfo.LastWriteTime) { throw "$f is newer than winmm.dll: build first" }
}

# --- nothing private: Steam ids, personal paths, e-mail addresses, open places in the texts, your own list
$private = @('7656119\d{10}', 'C:[\\/]+Users[\\/]+\w', '\b[D-Z]:[\\/]+\w{3,}[\\/]', '[\w.+-]{2,}@[\w-]{2,}\.[a-z]{2,}', '<<USE[R]')
$list = Join-Path $root "private-strings.txt"
if (Test-Path $list) { $private += Get-Content $list | Where-Object { $_.Trim() } | ForEach-Object { [regex]::Escape($_.Trim()) } }
else { Write-Warning "No private-strings.txt: only general patterns are checked, not your own names." }
$bad = @()
foreach ($f in $source) {
    $text = $latin1.GetString([System.IO.File]::ReadAllBytes((Join-Path $root $f)))
    if ($text.Contains("`0") -or $f -match '\.(orig|rej|bak)$') { $bad += "$f : binary or leftover file" }
    foreach ($p in $private) { if (($m = [regex]::Match($text, $p, "IgnoreCase")).Success) { $bad += "$f : $($m.Value)" } }
    foreach ($p in $private) { if ($f -match $p) { $bad += "$f : the file name" } }
}
foreach ($t in $dllText, $dllText.Replace("`0", "")) {   # plain and UTF-16 strings
    foreach ($p in $private) { if (($m = [regex]::Match($t, $p, "IgnoreCase")).Success) { $bad += "winmm.dll : $($m.Value)" } }
}
if ($bad) { throw "Private or foreign content, nothing packed:`n  " + (($bad | Select-Object -Unique) -join "`n  ") }

# --- the zips ("/" in the entry names, no Compress-Archive)
function Write-Zip([string]$path, $entries) {
    if (Test-Path $path) { throw "$path already exists - delete it or bump the version." }
    $zip = [System.IO.Compression.ZipFile]::Open($path, "Create")
    try { foreach ($k in $entries.Keys) { [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $entries[$k], $k) | Out-Null } }
    finally { $zip.Dispose() }
    Write-Host "$path  $($entries.Count) files  SHA-256 $((Get-FileHash $path).Hash)"
}
$docs = "Psychies-No-Return-Coop/"
$player = [ordered]@{ "winmm.dll" = $dllInfo.FullName; "tlou2-coop.ini" = "$root\dist\tlou2-coop.ini"
    "${docs}INSTALL.txt" = "$root\dist\INSTALL.txt"; "${docs}SOURCE.txt" = "$root\dist\SOURCE.txt"; "${docs}CHANGELOG.txt" = "$root\CHANGELOG.md"
    "${docs}LICENSE.txt" = "$root\LICENSE"; "${docs}NOTICE.txt" = "$root\NOTICE"; "${docs}NOTICE-PSYCHIES.txt" = "$root\NOTICE-PSYCHIES" }
foreach ($l in Get-ChildItem "$root\licenses" -File) { $player["${docs}licenses/$($l.Name)"] = $l.FullName }
$tree = [ordered]@{}
foreach ($f in $source) { $tree["psychies-no-return-coop-$v/" + $f.Replace("\", "/")] = Join-Path $root $f }
Write-Zip (Join-Path $Out "Psychies-No-Return-Coop-$v.zip") $player
Write-Zip (Join-Path $Out "psychies-no-return-coop-$v-source.zip") $tree
