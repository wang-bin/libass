test_src = files('test.c')

libass_test = executable(
    'libass_test',
    test_src,
    install: false,
    include_directories: incs,
    dependencies: deps + png_deps,
    link_with: libass_for_tools,
)

if freetype
    executable(
        'pingfang_ft',
        files('pingfang_ft.c'),
        install: false,
        include_directories: incs,
        dependencies: deps,
        link_with: libass_for_tools,
    )
endif

if coretext
    pingfang_ct = executable(
        'pingfang_ct',
        files('pingfang_ct.c'),
        install: false,
        include_directories: incs,
        dependencies: deps,
        link_with: libass_for_tools,
    )
    test('pingfang_coretext', pingfang_ct)
endif

