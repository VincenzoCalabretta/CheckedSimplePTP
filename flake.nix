{
  description = "safe_ptp: bare-KVM PTP ring testbed";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };
      llvm = pkgs.llvmPackages_21;
    in {
      devShells.${system}.default = pkgs.mkShell {
        packages = [
          pkgs.bazel_9
          llvm.clang
          llvm.llvm
          pkgs.lld
          pkgs.linuxHeaders
          pkgs.gdb
          pkgs.file
        ];
        shellHook = ''
          export CC=${llvm.clang}/bin/clang
          export CXX=${llvm.clang}/bin/clang++
          export LLVM_COV=${llvm.llvm}/bin/llvm-cov
          export LLVM_PROFDATA=${llvm.llvm}/bin/llvm-profdata
        '';
      };
    };
}
