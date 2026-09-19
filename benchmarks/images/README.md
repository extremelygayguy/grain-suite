# Grain Studio benchmark images

Large, user-supplied images belong in `local/`. Git ignores their bytes while
`manifest.json` records the stable fixture name, type, size, and checksum.
This keeps performance tests repeatable on the workstation without silently
adding camera originals to ordinary Git history.

Build and run the source-load benchmark with:

```sh
cmake --build build --target grain_source_benchmark
./build/grain_source_benchmark benchmarks/images/local/*
```

The timer covers reader construction, RAW development, conversion to the
immutable UNORM16 source snapshot, and writing that snapshot to its unique
temporary RasterStore.

Append comparable measurements to `../results.csv`. Mark whether the source
was cold or already in the operating-system cache; the distinction dominates
large files on external storage.
