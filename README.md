# Taiji Compression

Taiji is a lossless command-line compressor for byte streams. It reads from standard input and writes to standard output, so it can be used in a shell pipeline or with redirected files.

The encoder processes up to 32 MiB at a time. It models byte sequences using previous matches and range coding. For blocks with a detectable numeric layout, it can split values into byte lanes and encode their symbols separately. The decoder reconstructs the original bytes from the compressed stream.

## Build

Use a C++20 compiler with 128-bit integer support and the zlib development headers and library. From the repository root, run:

```sh
c++ -O3 -std=c++20 -ffp-contract=off src/taiji.cpp -lz -o taiji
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

The stream carries the information needed for decoding. No trained dictionary or original filename is required.
