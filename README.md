# Taiji Compression

Taiji is a lossless command-line compressor for byte streams. It reads from standard input and writes to standard output, so it can be used in a shell pipeline or with redirected files.

The encoder processes up to 32 MiB at a time. It models byte sequences using previous matches and range coding. For blocks with a detectable numeric layout, it can split values into byte lanes and encode their symbols separately. The decoder reconstructs the original bytes from the compressed stream.

## Download

| Platform | Download v1.4.0-dev | First run in the download or extracted folder |
| --- | --- | --- |
| Windows x64 | [taiji.exe](https://github.com/HuggingAI/taiji-compression/releases/download/v1.4.0-dev/taiji.exe) | Open Command Prompt and run `taiji.exe --version`. |
| macOS 13+ (Apple Silicon and Intel) | [Universal .tar.gz](https://github.com/HuggingAI/taiji-compression/releases/download/v1.4.0-dev/taiji-1.4.0-dev-macos-universal.tar.gz) | Extract the archive and run `./taiji --version` in Terminal. |
| Linux x86-64 | [Linux .tar.gz](https://github.com/HuggingAI/taiji-compression/releases/download/v1.4.0-dev/taiji-1.4.0-dev-linux-x86_64.tar.gz) | Extract the archive and run `./taiji --version` in a shell. |

The [release notes](https://github.com/HuggingAI/taiji-compression/releases/tag/v1.4.0-dev) include compression and decompression commands for each platform and SHA-256 checksums.

## Build

Use a C++20 compiler with 128-bit integer support and the development headers and libraries for zlib and liblzma. From the repository root, run:

```sh
c++ -O3 -std=c++20 -ffp-contract=off src/taiji.cpp -llzma -lz -o taiji
```

## Usage

Choose new paths for the outputs. Shell redirection truncates an existing file.

```sh
./taiji compress < input.bin > input.tjs
./taiji decompress < input.tjs > restored.bin
cmp input.bin restored.bin
```

For a smaller archive when additional encoding time is acceptable, use `compress-bidir`. It tries each block in forward and reverse byte order and stores the smaller result. Decoding uses the direction stored with each block.

```sh
./taiji compress-bidir < input.bin > compact.tjs
./taiji decompress < compact.tjs > restored.bin
```

Archives created by `compress-bidir` require a decoder that supports this mode. The current decoder also reads earlier Taiji streams.

For the size-oriented mode, use `compress-ratio`. It compares complete block representations including XZ, block-sorted prediction, and candidates for structured data. Use the matching decoder from the same release.

```sh
./taiji compress-ratio < input.bin > ratio.tjs
./taiji decompress < ratio.tjs > restored.bin
cmp input.bin restored.bin
```

The stream carries the information needed for decoding. No trained dictionary or original filename is required.
