# Compile le plugin Jellyfin (SDK .NET via Docker), produit l'archive et met à jour le dépôt de
# plugins (plugin-repo/manifest.json). Usage : .\plugin\build.ps1 -Version 1.0.0.0 -Changelog "..."
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Changelog = "",
    [string]$TargetAbi = "12.4.0.0"
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$proj = Join-Path $PSScriptRoot 'Jellyfin.Plugin.RaidtechRpc'
$out = Join-Path $PSScriptRoot 'out'
$repo = Join-Path $root 'plugin-repo'
$guid = 'fadaa534-4819-4e50-8f46-d97a11a6cffc'
$rawBase = 'https://raw.githubusercontent.com/raidoudou/raidtech-rpc/main/plugin-repo'

Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
docker run --rm -v "${PSScriptRoot}:/src" -w /src/Jellyfin.Plugin.RaidtechRpc mcr.microsoft.com/dotnet/sdk:10.0 `
    dotnet build -c Release -o /src/out "-p:Version=$Version" "-p:AssemblyVersion=$Version" "-p:FileVersion=$Version"
if ($LASTEXITCODE -ne 0) { throw "échec de la compilation" }

New-Item -ItemType Directory -Force $repo | Out-Null
$zipName = "raidtech-rpc_$Version.zip"
$zip = Join-Path $repo $zipName
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $out 'Jellyfin.Plugin.RaidtechRpc.dll') -DestinationPath $zip
$md5 = (Get-FileHash $zip -Algorithm MD5).Hash.ToLowerInvariant()

$manifestPath = Join-Path $repo 'manifest.json'
$entry = [ordered]@{
    version   = $Version
    changelog = $Changelog
    targetAbi = $TargetAbi
    sourceUrl = "$rawBase/$zipName"
    checksum  = $md5
    timestamp = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
}
$versions = @($entry)
if (Test-Path $manifestPath) {
    $old = Get-Content -Raw $manifestPath | ConvertFrom-Json
    $versions += @($old[0].versions | Where-Object { $_.version -ne $Version })
}
$manifest = @([ordered]@{
    guid        = $guid
    name        = 'Raidtech RPC'
    description = "Statut Discord (Rich Presence) côté serveur : bouton Discord, liaison depuis le profil et invitation à la première connexion."
    overview    = "Affiche ce que les utilisateurs regardent sur leur profil Discord, via le service raidtech-rpc."
    owner       = 'raidoudou'
    category    = 'General'
    imageUrl    = ''
    versions    = $versions
})
ConvertTo-Json -InputObject $manifest -Depth 6 | Set-Content -Encoding utf8 $manifestPath
Write-Host "Archive : $zipName (md5 $md5)"
Write-Host "Manifeste : $manifestPath"
