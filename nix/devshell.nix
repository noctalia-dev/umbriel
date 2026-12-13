{
  pkgs,
  umbriel,
}:
pkgs.mkShell {
  inputsFrom = [ umbriel ];

  # glibc rejects _FORTIFY_SOURCE at the debug profile's -O0, and werror
  # promotes that diagnostic to a build failure.
  hardeningDisable = [
    "fortify"
    "fortify3"
  ];

  nativeBuildInputs = with pkgs; [
    # The completion test drives `complete` and `compgen`, which stdenv's bash leaves out.
    bashInteractive
    just
    lefthook
    meson
    ninja
    pkg-config
    wayland-scanner
    dbus
    dinit
    llvmPackages_22.clang-tools
    llvmPackages_22.libclang
    gnugrep
    gnused
    findutils
    gdb
    grim
    jq
    foot
    python3
	nodejs
    imagemagick
    procps
    xwayland
    wl-clipboard
  ];

  shellHook = ''
    echo " Umbriel dev-shell | 'just --list' to see available tasks"
  '';
}
