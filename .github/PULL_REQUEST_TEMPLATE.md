## Summary
Describe the change and motivation concisely.

## Verification
- [ ] `ctest --test-dir build --output-on-failure` passes locally (or via Windows CI)
- [ ] Preserves Zero Process Touch (`OpenProcess` / memory reads / DLL injection never used)
- [ ] Preserves strict VRAM residency on real-time paths

## Hardware Tested (if applicable)
- **GPU:**
- **OS / Display:**
