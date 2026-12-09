# Standalone assembly examples

Run these commands from the repository root after building `cfabric`.

## ARM64

`arm64-answer.s` adds two values and returns 42. On an ARM64 host, run it
directly or build an executable.

```sh
./cfabric examples/asm/arm64-answer.s
echo $?  # 42

./cfabric --exe examples/asm/arm64-answer.s -o /tmp/cfabric-asm-answer
/tmp/cfabric-asm-answer
echo $?  # 42
```

## x86-64 and RV64

Both fence files define `example_fence` for the C caller in `call-fence.c`.
Use the command for your host architecture to link and run in the JIT.

```sh
./cfabric --link examples/asm/call-fence.c examples/asm/x64-fence.s
./cfabric --link examples/asm/call-fence.c examples/asm/rv64-fence.s
```

Inspect the encoding for any target from any supported host.

```sh
./cfabric --arch=arm64 --emit-only --disasm examples/asm/arm64-answer.s
./cfabric --arch=x64 --emit-only --disasm examples/asm/x64-fence.s
./cfabric --arch=rv64 --emit-only --disasm examples/asm/rv64-fence.s
```

See the [assembly reference](../../docs/assembly.md) for supported syntax and
instructions.
