# cykossink (ports/gstreamer/cykos): audio output on CykOS.
plugin_sources += {
  'cykos': pathsep.join([meson.current_source_dir() / 'gstcykossink.c'])
}

if get_option('cykos').enabled()
  gstcykos = library('gstcykos',
    'gstcykossink.c',
    c_args : gst_plugins_good_args,
    include_directories : [configinc, libsinc],
    dependencies : [gstaudio_dep, gstbase_dep],
    install : true,
    install_dir : plugins_install_dir)
  plugins += [gstcykos]
endif
