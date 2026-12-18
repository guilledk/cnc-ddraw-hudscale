# Dev shell for cross-compiling cnc-ddraw (32-bit Windows DLL) on NixOS.
#   nix-shell --run make
{ pkgs ? import <nixpkgs> { } }:
pkgs.mkShell {
  nativeBuildInputs = [
    pkgs.pkgsCross.mingw-msvcrt-i686.buildPackages.gcc
    pkgs.gnumake
    pkgs.git
  ];
}
