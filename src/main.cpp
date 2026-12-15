name: Build Far Cry 3 KBM SPRX

on:
  push:
  workflow_dispatch:

jobs:
  build:
    runs-on: ubuntu-latest
    container:
      image: nyirsh/vitals-ps3-sdk:latest
    steps:
      - name: Checkout repo
        uses: actions/checkout@v4

      - name: Compile & Sign SPRX for HEN
        run: |
          PPU_CXX=$(which ppu-g++ 2>/dev/null || find / -name "ppu-g++" -type f 2>/dev/null | head -n 1)
          echo "Found ppu-g++: $PPU_CXX"
          PPU_BIN=$(dirname "$PPU_CXX")
          export PS3DEV=$(dirname "$(dirname "$PPU_BIN")")
          export PSL1GHT="$PS3DEV/psl1ght"
          [ ! -d "$PSL1GHT/ppu/include" ] && export PSL1GHT="$PS3DEV"
          export PATH="$PPU_BIN:$PS3DEV/bin:$PSL1GHT/host/bin:$PATH"
          echo "PS3DEV=$PS3DEV PSL1GHT=$PSL1GHT"
          ls "$PS3DEV/bin" "$PPU_BIN" 2>/dev/null || true
          make PS3DEV="$PS3DEV" PSL1GHT="$PSL1GHT"

      - name: Upload SPRX Artifact
        uses: actions/upload-artifact@v4
        with:
          name: farcry3_kbm-sprx
          path: farcry3_kbm.sprx
