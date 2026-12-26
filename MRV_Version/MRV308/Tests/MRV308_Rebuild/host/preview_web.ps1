# MRV308_Rebuild - build an offline preview of the web UI with a mocked board API.
#   pwsh host/preview_web.ps1        -> build/web_preview.html (open it in any browser)
# The preview is web/index.html with web/mock_api.js (and fw/api_meta.json inlined) injected
# before the page script. It is for layout and logic checks only: it says nothing about the
# real firmware, the HTTP limits or five concurrent sessions (tests W-1..W-6 need the board).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$html = Get-Content -Raw (Join-Path $root 'web/index.html')
$meta = Get-Content -Raw (Join-Path $root 'fw/api_meta.json')
$null = $meta | ConvertFrom-Json                                  # must parse
$mock = (Get-Content -Raw (Join-Path $root 'web/mock_api.js')).Replace('__META__', $meta)
$marker = "<script>`n'use strict';"
if (-not $html.Contains($marker)) { $marker = "<script>`r`n'use strict';" }
if (-not $html.Contains($marker)) { throw 'page script marker not found in web/index.html' }
$banner = '<div style="background:#a86400;color:#fff;padding:.3em 1em;font:13px system-ui">PREVIEW with mocked data (web/mock_api.js), not a board</div>'
$out = $html.Replace('<body ', "<body data-preview=""1"" ").Replace($marker, "<script>`n$mock`n</script>`n$banner`n$marker")
$dir = Join-Path $root 'build'
New-Item -ItemType Directory -Force $dir | Out-Null
$dst = Join-Path $dir 'web_preview.html'
Set-Content -Path $dst -Value $out -Encoding utf8NoBOM
Write-Host "wrote $dst"
