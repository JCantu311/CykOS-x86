# Xcykws: the X server in a cykws window (see cykws.c).
srcs = [
    'cykws.c',
    '../../mi/miinitext.c',
    '../../mi/miinitext.h',
]

# libcykwin and libcykgfx (ports/libcykwin) with libcykgfx's image decoders.
cykwin_dep = declare_dependency(
    link_args: ['-lcykwin', '-lcykgfx', '-lpng16', '-ljpeg', '-lwebp', '-lsharpyuv', '-lz', '-lm'],
)

executable(
    'Xcykws',
    srcs,
    include_directories: inc,
    dependencies: [common_dep, cykwin_dep],
    link_with: [
        libxserver_main,
        libxserver_fb,
        libxserver,
        libxserver_xkb_stubs,
        libxserver_xi_stubs,
        libxserver_glx,
        libglxvnd,
    ],
    install: true,
)
