param(
    [Parameter(Mandatory=$true)][string]$Build,
    [Parameter(Mandatory=$true)][string]$Content,
    [string]$State = (Join-Path $env:LOCALAPPDATA 'OpenITG-Browser'),
    [ValidateRange(1,65535)][int]$Port = 8000
)
$ErrorActionPreference = 'Stop'
$server = Join-Path $PSScriptRoot 'serve.py'
if (Get-Command py -ErrorAction SilentlyContinue) {
    & py -3 $server --build $Build --content $Content --state $State --port $Port
} elseif (Get-Command python -ErrorAction SilentlyContinue) {
    & python $server --build $Build --content $Content --state $State --port $Port
} else {
    throw 'Python 3.9 or later is required.'
}
exit $LASTEXITCODE
