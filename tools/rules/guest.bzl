"""Freestanding guest ELF build rule.

The rule compiles each source to an object with the configured Clang compiler
and links the objects without libc, host startup files, or compiler-rt.
"""

_BASE_FLAGS = [
    "-std=c17",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-ffreestanding",
    "-fno-stack-protector",
    "-fno-builtin",
    "-mno-red-zone",
    "-mno-sse",
    "-mno-mmx",
    "-fno-pic",
    "-fno-pie",
    "-O2",
    "-g",
]

def _guest_elf_impl(ctx):
    toolchain = ctx.toolchains["@bazel_tools//tools/cpp:toolchain_type"]
    compiler = toolchain.cc.compiler_executable
    out = ctx.actions.declare_file(ctx.label.name + ".elf")
    objects = []

    header_inputs = ctx.files.hdrs + [ctx.file.linker_script]
    all_inputs = depset(
        ctx.files.srcs + ctx.files.uninstrumented_srcs + header_inputs,
        transitive = [toolchain.cc.all_files],
    )

    def compile_one(src, extra_flags, tag):
        obj = ctx.actions.declare_file(ctx.label.name + "." + tag + "." + src.basename + ".o")
        args = ctx.actions.args()
        args.add_all(_BASE_FLAGS)
        args.add_all(extra_flags)
        args.add("-c", src.path)
        args.add("-o", obj.path)
        ctx.actions.run(
            executable = compiler,
            arguments = [args],
            inputs = all_inputs,
            outputs = [obj],
            mnemonic = "GuestCompile",
            progress_message = "Compiling guest source %{input}",
        )
        objects.append(obj)

    for src in ctx.files.srcs:
        compile_one(src, ctx.attr.copts, "cov")
    for src in ctx.files.uninstrumented_srcs:
        compile_one(src, [], "rt")

    args = ctx.actions.args()
    args.add("-nostdlib")
    args.add("-static")
    args.add("-g")
    args.add("-Wl,-T," + ctx.file.linker_script.path)
    args.add("-Wl,--build-id=none")
    args.add("-Wl,-z,noexecstack")
    args.add("-o", out.path)
    args.add_all(objects)
    ctx.actions.run(
        executable = compiler,
        arguments = [args],
        inputs = depset(objects + [ctx.file.linker_script], transitive = [toolchain.cc.all_files]),
        outputs = [out],
        mnemonic = "GuestLink",
        progress_message = "Linking freestanding guest %{output}",
    )
    return [DefaultInfo(files = depset([out]))]

guest_elf = rule(
    implementation = _guest_elf_impl,
    attrs = {
        "srcs": attr.label_list(allow_files = [".c"], mandatory = True),
        "uninstrumented_srcs": attr.label_list(allow_files = [".c"]),
        "hdrs": attr.label_list(allow_files = [".h"]),
        "linker_script": attr.label(allow_single_file = [".ld"], mandatory = True),
        "copts": attr.string_list(),
    },
    toolchains = ["@bazel_tools//tools/cpp:toolchain_type"],
)
