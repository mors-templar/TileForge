# Runs the TileForge presentation on Windows, in Docker.
#   powershell -ExecutionPolicy Bypass -File scripts\present.ps1 -Prepare   (build it; needs internet once)
#   powershell -ExecutionPolicy Bypass -File scripts\present.ps1            (present; works offline)
# Anything else is passed on, for example: --seed 7
param(
    [switch]$Prepare,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$ShowArguments
)

$image = 'tileforge-show'
$root = Split-Path -Parent $PSScriptRoot

if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
    Write-Host 'Docker is not installed. Install Docker Desktop, then run this again.'
    exit 1
}
docker version --format '{{.Server.Version}}' | Out-Null
if ($LASTEXITCODE -ne 0) {
    Write-Host 'Docker is not running. Start Docker Desktop, wait until it is ready, then run this again.'
    exit 1
}

if ($Prepare) {
    docker build -t $image $root
    if ($LASTEXITCODE -ne 0) { Write-Host 'The build failed. The messages above say why.'; exit 1 }
    Write-Host ''
    Write-Host 'Ready. Run the same command without -Prepare to present.'
    exit 0
}

if (-not (docker images -q $image)) {
    Write-Host 'The presentation has not been built yet. Run this command once with -Prepare.'
    exit 1
}

# The show draws with UTF-8 characters.
$encoding = [Console]::OutputEncoding
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
try {
    docker run --rm -it --init --network none -e COLORTERM=truecolor $image @ShowArguments
    $code = $LASTEXITCODE
} finally {
    [Console]::OutputEncoding = $encoding
}
exit $code
