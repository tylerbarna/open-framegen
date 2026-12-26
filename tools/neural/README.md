# Training the motion network

A small network that corrects NVIDIA's motion vectors before the frames are warped. It is research: the app only uses it with `--neural`. Results are in [docs/dev/NOTEBOOK.md](../../docs/dev/NOTEBOOK.md).

Needs Python with `jax` (GPU), `optax` and `numpy`, plus `ffmpeg`. NVIDIA's motion comes from `ofg-bench` on Windows with an RTX card; the Python part also runs in WSL.

1. Record gameplay at 1440p and turn it into examples. Leave out the stretches you want to test on.

   ```
   python prepare.py recording.mp4 data/part0 --to 300 --skip 36-41,89-94
   ```

2. Add the hardware's motion for the same examples (writes `data/part0.flow`).

   ```
   ofg-bench --dump-flow data\part0 --backend nvof --quality quality
   ```

3. Find the exact moment of every middle frame (writes `data/part0.fit`).

   ```
   python timing.py data/part*
   ```

4. Train in two runs. The first teaches the network to find motion by itself, also for fast objects pasted into the footage and where the hardware's motion is hidden. The second polishes the picture. `--hold` keeps stretches for validation, in seconds. About 90 and 60 minutes on an RTX 2080. A fifth of the steps is enough to see whether an idea works.

   ```
   python train.py data/part* --out first.pkl --steps 45000 --size D --hold 52-66,158-172
   python train.py data/part* --out weights.pkl --steps 30000 --size D --rate 4e-4 --start first.pkl --polish --hold 52-66,158-172
   ```

5. Write the weights as shaders, rebuild, and switch the network on in the benchmark.

   ```
   python export.py weights.pkl ../../shaders/neural ../../src/gpu/neural_layout.h
   ofg-bench --neural --backend nvof --quality quality
   ```

Ten minutes of recording take up to 35 GB. Recordings can show account names and ids, so keep the data out of the repository.
