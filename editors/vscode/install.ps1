# Packs this folder into build\vizc-<version>.vsix and installs it in Visual Studio Code.
# -Version stamps another version on it (the VizC release's, from release.yml) instead of package.json's.
param([switch]$PackOnly, [string]$Version)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$packageText = Get-Content "$PSScriptRoot\package.json" -Raw
$package = $packageText | ConvertFrom-Json
if ($Version) {
    $package.version = $Version
    $packageText = $packageText -replace '("version"\s*:\s*)"[^"]*"', "`$1`"$Version`""
}
$build = Join-Path (Resolve-Path "$PSScriptRoot\..\..") 'build'
$vsix = Join-Path $build "vizc-$($package.version).vsix"
New-Item -ItemType Directory -Force $build | Out-Null
if (Test-Path $vsix) { Remove-Item $vsix }

$manifest = @"
<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011">
  <Metadata>
    <Identity Language="en-US" Id="$($package.name)" Version="$($package.version)" Publisher="$($package.publisher)" />
    <DisplayName>$($package.displayName)</DisplayName>
    <Description xml:space="preserve">$($package.description)</Description>
    <Categories>$($package.categories -join ',')</Categories>
    <Properties>
      <Property Id="Microsoft.VisualStudio.Code.Engine" Value="$($package.engines.vscode)" />
    </Properties>
    <License>extension/LICENSE.txt</License>
  </Metadata>
  <Installation><InstallationTarget Id="Microsoft.VisualStudio.Code" /></Installation>
  <Dependencies />
  <Assets>
    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true" />
    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/README.md" Addressable="true" />
    <Asset Type="Microsoft.VisualStudio.Services.Content.License" Path="extension/LICENSE.txt" Addressable="true" />
  </Assets>
</PackageManifest>
"@
$contentTypes = @'
<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension=".js" ContentType="application/javascript" />
  <Default Extension=".json" ContentType="application/json" />
  <Default Extension=".md" ContentType="text/markdown" />
  <Default Extension=".txt" ContentType="text/plain" />
  <Default Extension=".vsixmanifest" ContentType="text/xml" />
</Types>
'@

$zip = [System.IO.Compression.ZipFile]::Open($vsix, 'Create')
try {
    foreach ($entry in @(@('extension.vsixmanifest', $manifest), @('[Content_Types].xml', $contentTypes))) {
        $writer = [System.IO.StreamWriter]::new($zip.CreateEntry($entry[0]).Open())
        $writer.Write($entry[1])
        $writer.Dispose()
    }
    $writer = [System.IO.StreamWriter]::new($zip.CreateEntry('extension/package.json').Open())
    $writer.Write($packageText)
    $writer.Dispose()
    foreach ($file in 'extension.js', 'language-configuration.json', 'README.md', 'syntaxes/vizc.tmLanguage.json') {
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$PSScriptRoot\$file", "extension/$file") | Out-Null
    }
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Resolve-Path "$PSScriptRoot\..\..\LICENSE"), 'extension/LICENSE.txt') | Out-Null
} finally { $zip.Dispose() }
Write-Host "Packed $vsix"

if (-not $PackOnly) {
    if (-not (Get-Command code -ErrorAction SilentlyContinue)) { throw "The 'code' command isn't on the PATH. In VS Code, use 'Extensions: Install from VSIX...' on $vsix" }
    code --install-extension $vsix --force
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    Write-Host 'Reload VS Code (Developer: Reload Window) to use it.'
}
