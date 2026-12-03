param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Confirm','Cancel')][string]$Action,
    [Parameter(Mandatory)][guid]$SourceThread,
    [guid]$DestinationThread,
    [string]$OperationId
)

$ErrorActionPreference = 'Stop'
$base = 'http://127.0.0.1:18763'
$page = Invoke-WebRequest "$base/" -UseBasicParsing -TimeoutSec 5
$match = [regex]::Match($page.Content, "const token='([0-9]+)'")
if (!$match.Success) { throw 'CoPoster settings did not return a local request token.' }

$body = @{ action=$Action.ToLowerInvariant()+'_handoff'; source=$SourceThread.ToString() }
if ($Action -eq 'Confirm') {
    if ($DestinationThread -eq [guid]::Empty) { throw 'Confirm requires the destination ID from the completed Codex handoff.' }
    $body.destination = $DestinationThread.ToString()
    if ($OperationId) { $body.operation_id = $OperationId }
}
$headers = @{ Origin=$base; 'X-CoPoster-Token'=$match.Groups[1].Value }
Invoke-RestMethod "$base/action" -Method Post -ContentType 'application/json' -Headers $headers -Body ($body | ConvertTo-Json -Compress) -TimeoutSec 10
