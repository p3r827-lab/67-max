name: Build simple PokeDaisy
on:
  push:
  workflow_dispatch:
permissions:
  contents: write
jobs:
  windows:
    runs-on: windows-latest
    steps:
      - name: Keep Linux line endings
        run: git config --global core.autocrlf false
      - uses: actions/checkout@v4
      - uses: msys2/setup-msys2@v2
        with:
          msystem: MINGW64
          update: true
      - name: Build
        shell: msys2 {0}
        run: SOURCE_DATE_EPOCH=0 bash build.sh
      - name: Publish release
        shell: pwsh
        env:
          GH_TOKEN: ${{ github.token }}
        run: |
          $ErrorActionPreference = 'Stop'
          @'
          $ErrorActionPreference = 'Stop'
          $ProgressPreference = 'SilentlyContinue'
          $base = 'https://github.com/${{ github.repository }}/releases/latest/download'
          Invoke-WebRequest "$base/files.txt" -OutFile "$PSScriptRoot\files.txt" -UseBasicParsing
          foreach ($line in Get-Content "$PSScriptRoot\files.txt") {
            $hash, $asset, $name = $line -split ' ', 3
            $path = Join-Path $PSScriptRoot $name
            if ((Test-Path -LiteralPath $path) -and (Get-FileHash -LiteralPath $path).Hash -eq $hash) { continue }
            Write-Host "Downloading $name"
            $tmp = Join-Path $PSScriptRoot 'download.zip'
            Invoke-WebRequest "$base/$asset" -OutFile $tmp -UseBasicParsing
            Expand-Archive -LiteralPath $tmp -DestinationPath $PSScriptRoot -Force
            Remove-Item $tmp
          }
          Write-Host 'Up to date.'
          '@ | Set-Content PokeDaisy-simple\update.ps1
          "@echo off`r`npowershell -NoProfile -ExecutionPolicy Bypass -File ""%~dp0update.ps1""`r`npause" | Set-Content PokeDaisy-simple\update.bat

          New-Item -ItemType Directory release | Out-Null
          $list = foreach ($f in Get-ChildItem PokeDaisy-simple -File) {
            $asset = ($f.Name -replace '[^A-Za-z0-9._-]', '_') + '.zip'
            Compress-Archive -LiteralPath $f.FullName -DestinationPath "release\$asset"
            "$((Get-FileHash -LiteralPath $f.FullName).Hash) $asset $($f.Name)"
          }
          $list | Set-Content release\files.txt
          Compress-Archive -Path PokeDaisy-simple\* -DestinationPath release\PokeDaisy-simple.zip
          $assets = (Get-ChildItem release -File).FullName
          gh release create "build-${{ github.run_number }}" @assets --title "Build ${{ github.run_number }}" --notes "Automatic build" --target "${{ github.sha }}"
