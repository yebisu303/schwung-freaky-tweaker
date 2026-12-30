# deploy.ps1 — Freaky Tweaker をビルドして配布用tarballを作る
#
# 使い方:
#   .\deploy.ps1 freaky-tweaker-v0.59.tar.gz
#   .\deploy.ps1 freaky-tweaker-v0.59.tar.gz -Install      # scp で Move へ転送まで行う
#
# やること:
#   1. tarball を展開 (freakytweaker/ ができる)
#   2. Docker で aarch64 向けにクロスビルド
#   3. dist/freakytweaker/ を tarball に圧縮
#   4. -Install 指定時は Move へ scp
#
# 初回のみ Docker Desktop が必要。apt-get は毎回走るので数十秒かかる。
# 速くしたければ下の $UseCachedImage を $true にする (後述のDockerfileを使う)。

param(
    [Parameter(Mandatory = $true)][string]$Tarball,
    [switch]$Install,
    [string]$MoveHost = "ableton@move.local",
    [string]$MovePath = "/data/UserData/schwung/modules/overtake/"
)

$ErrorActionPreference = "Stop"
$UseCachedImage = $false   # Dockerfile でイメージを作ってあれば $true にする
$DeployScriptVersion = "4"  # 起動時に表示する。古いスクリプトを実行していないかの確認用
Write-Host "==> deploy.ps1 v$DeployScriptVersion  (cwd: $((Get-Location).Path))"

# tarball は相対パスで渡されることが多い。下の「一時フォルダへコピーして再実行」の
# 経路では作業ディレクトリの扱いが変わり、相対パスを見失って
# "Not found: freaky-tweaker-vX.tar.gz" になる。先に絶対パスへ直しておく。
if (-not [System.IO.Path]::IsPathRooted($Tarball)) {
    $Tarball = Join-Path (Get-Location).Path $Tarball
}

# このスクリプト自身が展開先 (freakytweaker\) の中にある場合、展開で自分が
# 上書き・削除されてしまう。一時フォルダへコピーしてそちらを実行し直す。
$self = $MyInvocation.MyCommand.Path
$target = Join-Path (Get-Location).Path "freakytweaker"
if ($self -and $self.StartsWith($target, [System.StringComparison]::OrdinalIgnoreCase)) {
    $tmp = Join-Path $env:TEMP "ft-deploy-$([guid]::NewGuid().ToString('N')).ps1"
    Copy-Item $self $tmp
    Write-Host "==> Script lives inside the extract dir; re-running from $tmp"
    # 絶対パスに直した $Tarball を渡す (PSBoundParameters には元の相対パスが入っている)
    $args2 = @{} + $PSBoundParameters
    $args2["Tarball"] = $Tarball
    & $tmp @args2
    $code = $LASTEXITCODE
    Remove-Item $tmp -ErrorAction SilentlyContinue
    exit $code
}

if (-not (Test-Path $Tarball)) {
    Write-Host "    Looked for: $Tarball"
    Write-Host "    Files here: $((Get-ChildItem -Filter '*.tar.gz' | ForEach-Object Name) -join ', ')"
    throw "Not found: $Tarball"
}

# 1. 展開
Write-Host "==> Extract: $Tarball"
# 【重要】freakytweaker\ フォルダ**本体は消さず、中身だけ**消す (v3)。
# 以前は Remove-Item -Recurse でフォルダごと消していたが、フォルダを別のプロセスが
# 開いていると (Claude デスクトップアプリの接続フォルダ、エクスプローラー、エディタ、
# そこを cwd にしたターミナルなど)、中身を全部消した**あと**で本体の削除に失敗し、
# 「空のフォルダだけ残ってビルドは止まる」状態になった (v1.9.0 で実際に発生)。
# 中身の削除に失敗した項目があっても止めない: tar は既存ファイルを上書きするので、
# ビルドには影響しない (build.sh はソースを明示的に列挙しているため、古いファイルが
# 残っていても拾わない)。残った項目は警告として表示する。
# 【v4】freakytweaker\docs\ の PDF (説明書・FX Reference・Factory パッチ一覧) は tarball に入っていないので、
# 中身を消す前に一時フォルダへ退避し、展開のあとで戻す。v3 まではインストールのたびに PDF が消えていた (v1.13.7 で発覚)。
$pdfKeep = $null
if (Test-Path "freakytweaker\docs") {
    $pdfs = @(Get-ChildItem -LiteralPath "freakytweaker\docs" -Filter "*.pdf" -File -ErrorAction SilentlyContinue)
    if ($pdfs.Count -gt 0) {
        $pdfKeep = Join-Path $env:TEMP "ft-docs-$([guid]::NewGuid().ToString('N'))"
        New-Item -ItemType Directory -Path $pdfKeep | Out-Null
        $pdfs | Copy-Item -Destination $pdfKeep
        Write-Host "==> Keep $($pdfs.Count) PDF(s) from freakytweaker\docs"
    }
}
if (Test-Path "freakytweaker") {
    Get-ChildItem -LiteralPath "freakytweaker" -Force |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    $left = @(Get-ChildItem -LiteralPath "freakytweaker" -Force -Recurse -File -ErrorAction SilentlyContinue)
    if ($left.Count -gt 0) {
        Write-Host "    (warning) $($left.Count) file(s) could not be removed (in use?). They will be overwritten:"
        $left | Select-Object -First 5 | ForEach-Object { Write-Host "      $($_.FullName)" }
    }
}
try {
    tar xzf $Tarball
} finally {
    # 退避した PDF を戻す (展開に失敗しても戻す)。戻し終えたら一時フォルダを消す
    if ($pdfKeep) {
        if (-not (Test-Path "freakytweaker\docs")) { New-Item -ItemType Directory -Path "freakytweaker\docs" -Force | Out-Null }
        Get-ChildItem -LiteralPath $pdfKeep -File | Copy-Item -Destination "freakytweaker\docs" -Force
        Remove-Item -LiteralPath $pdfKeep -Recurse -Force -ErrorAction SilentlyContinue
    }
}
if (-not (Test-Path "freakytweaker\scripts\build.sh")) { throw "freakytweaker/scripts/build.sh missing after extract" }

# 2. クロスビルド
Write-Host "==> Cross-build (Docker)"
Push-Location "freakytweaker"
try {
    $work = (Get-Location).Path
    if ($UseCachedImage) {
        docker run --rm --platform linux/amd64 -v "${work}:/work" -w /work freakytweaker-build `
            sh -c "CROSS_PREFIX=aarch64-linux-gnu- ./scripts/build.sh && file dist/freakytweaker/dsp.so"
    } else {
        docker run --rm --platform linux/amd64 -v "${work}:/work" -w /work debian:bookworm `
            sh -c "apt-get update -qq && apt-get install -y -qq gcc-aarch64-linux-gnu file > /dev/null && CROSS_PREFIX=aarch64-linux-gnu- ./scripts/build.sh && file dist/freakytweaker/dsp.so"
    }
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }

    # 3. 圧縮
    Write-Host "==> Package"
    Push-Location "dist"
    try {
        if (Test-Path "freaky-tweaker-fx-module.tar.gz") { Remove-Item "freaky-tweaker-fx-module.tar.gz" }
        tar -czf freaky-tweaker-fx-module.tar.gz freakytweaker
        Write-Host "    -> $((Get-Location).Path)\freaky-tweaker-fx-module.tar.gz"
    } finally { Pop-Location }

    # 4. 転送 (任意)
    if ($Install) {
        Write-Host "==> Install to $MoveHost"
        scp -r "dist\freakytweaker" "${MoveHost}:${MovePath}"
        if ($LASTEXITCODE -ne 0) { throw "scp failed" }
        ssh $MoveHost "chmod -R a+rwX ${MovePath}freakytweaker"
        Write-Host "    Done. Reopen the module on Move."
    }
} finally { Pop-Location }

Write-Host "==> Done"
