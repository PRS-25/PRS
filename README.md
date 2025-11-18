# PRS

An Efficient Parallel SAT Framework


## Build

```bash
chmod +x build.sh
./build.sh
```

The executable will be placed in `build/prs`.  


## Run
```bash
./build/prs <cnf-file> [options]
```

Useful options include:

- `--threads=<n>`: number of solver threads (default 32)
- `--sharing=<0|1>`: enable clause sharing between parallel workers (default 1)
- `--prs_preprocess=<0|1>`: enable PRS preprocessing (default 1)


## Structure

- `src/`: solver sources, including preprocessing, CDCL, and option parsing code
- `third_party/`: vendored dependencies such as Kissat, m4ri, YalSAT, and Eigen
- `build.sh`: scripts to build everything
- `LICENSE`: LICENSE
