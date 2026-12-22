project('tuxdroid-capture', 'c',
  version: '0.1.0-dev',
  license: 'GPL-3.0-or-later',
  default_options: [
    'c_std=c17',
    'buildtype=debugoptimized',
    'warning_level=3',
    'werror=true',
  ],
)

cc = meson.get_compiler('c')
m_dep = cc.find_library('m', required: false)
threads_dep = dependency('threads')

glib_dep       = dependency('glib-2.0', version: '>= 2.74', required: true)
gio_dep        = dependency('gio-2.0', version: '>= 2.74', required: true)
cairo_dep      = dependency('cairo', required: true)
pangocairo_dep = dependency('pangocairo', required: true)
gtk4_dep       = dependency('gtk4', version: '>= 4.16', required: get_option('ui'))
pipewire_dep   = dependency('libpipewire-0.3', version: '>= 1.0', required: get_option('pipewire'))
avcodec_dep    = dependency('libavcodec', required: get_option('ffmpeg'))
avutil_dep     = dependency('libavutil', required: get_option('ffmpeg'))
swresample_dep = dependency('libswresample', required: get_option('ffmpeg'))
vulkan_dep     = dependency('vulkan', required: get_option('vulkan'))
egl_dep        = dependency('egl', required: get_option('egl'))
glesv2_dep     = dependency('glesv2', required: get_option('egl'))
avahi_dep      = dependency('avahi-client', required: get_option('avahi'))
avahi_glib_dep = dependency('avahi-glib', required: get_option('avahi'))
glslc_prog     = find_program('glslc', required: false)

inc = include_directories('include')

# Compiled SPIR-V shaders (when glslc is available)
shader_spvs = []
if glslc_prog.found()
  foreach s : ['quad.vert', 'color.frag', 'scale.frag', 'nv12_pack.frag']
    shader_spvs += custom_target(s + '.spv',
      input: 'shaders/' + s,
      output: s + '.spv',
      command: [glslc_prog, '-O', '@INPUT@', '-o', '@OUTPUT@'],
      build_by_default: true,
      install: true,
      install_dir: get_option('datadir') / 'tuxdroid-capture' / 'shaders',
    )
  endforeach
endif

# Agent B: complete pure C17 domain core (Batches B1 + B2 + B3)
tdc_core_lib = static_library('tdc_core',
  'src/core/composition.c',
  'src/core/device_profile.c',
  'src/core/capture_profile.c',
  'src/core/diagnostics_model.c',
  'src/core/redaction.c',
  'src/core/adb_parse.c',
  'src/core/nearby_correlator.c',
  'src/core/config_schema.c',
  'src/core/pair_flow.c',
  'src/core/controller.c',
  include_directories: [inc, include_directories('src/core')],
  dependencies: [m_dep],
)
tdc_core_pure_lib = tdc_core_lib

tdc_protocol_lib = static_library('tdc_protocol',
  'src/media/protocol.c',
  include_directories: inc,
)

tdc_platform_lib = static_library('tdc_platform',
  'src/platform/clock.c',
  'src/platform/secret.c',
  'src/platform/config_store.c',
  'src/platform/process.c',
  include_directories: [inc, include_directories('src/platform')],
)

tdc_audio_ring_lib = static_library('tdc_audio_ring',
  'src/media/audio_ring.c',
  include_directories: [inc, include_directories('src/media')],
  dependencies: [m_dep],
)

tdc_render_lib = static_library('tdc_render',
  'src/render/slate.c',
  'src/render/preview_bridge.c',
  'src/render/cpu_renderer.c',
  include_directories: [inc, include_directories('src/render')],
  dependencies: [cairo_dep, pangocairo_dep, threads_dep, m_dep],
  link_with: [tdc_protocol_lib, tdc_core_pure_lib],
)

if vulkan_dep.found()
  tdc_vk_lib = static_library('tdc_vk',
    'src/render/vk_renderer.c',
    include_directories: [inc, include_directories('src/render')],
    dependencies: [vulkan_dep, m_dep],
    link_with: [tdc_core_lib],
  )
endif

if egl_dep.found() and glesv2_dep.found()
  tdc_gl_lib = static_library('tdc_gl',
    'src/render/gl_renderer.c',
    include_directories: [inc, include_directories('src/render')],
    dependencies: [egl_dep, glesv2_dep],
  )
endif

tdc_device_lib = static_library('tdc_device',
  'src/device/adb_client.c',
  'src/device/pair_executor.c',
  'src/device/scrcpy_argv.c',
  include_directories: [inc, include_directories('src/platform'), include_directories('src/device')],
  link_with: [tdc_platform_lib, tdc_core_pure_lib],
)

if avahi_dep.found() and avahi_glib_dep.found()
  tdc_mdns_lib = static_library('tdc_mdns',
    'src/device/mdns_provider.c',
    include_directories: [inc, include_directories('src/platform'), include_directories('src/device')],
    dependencies: [glib_dep, avahi_dep, avahi_glib_dep],
    link_with: [tdc_platform_lib],
  )
endif

if pipewire_dep.found()
  tdc_output_lib = static_library('tdc_output',
    'src/output/v4l2_probe.c',
    'src/output/v4l2_sink.c',
    'src/output/pw_mic.c',
    'src/output/mixer.c',
    'src/output/pw_camera.c',
    'src/output/pw_context.c',
    include_directories: [
      inc,
      include_directories('src/platform'),
      include_directories('src/media'),
      include_directories('src/render'),
      include_directories('src/output'),
    ],
    dependencies: [pipewire_dep, threads_dep, m_dep],
    link_with: [tdc_platform_lib, tdc_audio_ring_lib, tdc_render_lib],
  )

  tdc_receiver_lib = static_library('tdc_receiver',
    'src/receiver_test/pw_receiver.c',
    include_directories: [inc, include_directories('src/receiver_test')],
    dependencies: [pipewire_dep, threads_dep, m_dep],
  )
endif

have_ffmpeg = avcodec_dep.found() and avutil_dep.found() and swresample_dep.found()
if have_ffmpeg
  tdc_media_lib = static_library('tdc_media',
    'src/media/export_stream.c',
    'src/media/timing_csv.c',
    'src/media/av_clock.c',
    'src/media/audio_pipe.c',
    'src/media/decoder.c',
    include_directories: [inc, include_directories('src/platform'), include_directories('src/media')],
    dependencies: [avcodec_dep, avutil_dep, swresample_dep, threads_dep, m_dep],
    link_with: [tdc_protocol_lib, tdc_platform_lib, tdc_audio_ring_lib],
  )
endif

if have_ffmpeg and pipewire_dep.found()
  session_deps = [avcodec_dep, avutil_dep, swresample_dep, pipewire_dep, threads_dep, m_dep]
  session_links = [tdc_media_lib, tdc_render_lib, tdc_device_lib, tdc_output_lib, tdc_core_lib]
  if vulkan_dep.found()
    session_deps += [vulkan_dep]
    session_links += [tdc_vk_lib]
  endif
  tdc_session_lib = static_library('tdc_session',
    'src/media/session.c',
    'src/media/timed_video.c',
    include_directories: [
      inc,
      include_directories('src/platform'),
      include_directories('src/device'),
      include_directories('src/media'),
      include_directories('src/render'),
      include_directories('src/output'),
    ],
    dependencies: session_deps,
    link_with: session_links,
  )
endif

if have_ffmpeg and pipewire_dep.found() and avahi_dep.found() and avahi_glib_dep.found()
  tdc_backend_lib = static_library('tdc_backend',
    'src/platform/linux_backend.c',
    include_directories: [
      inc,
      include_directories('src/platform'),
      include_directories('src/device'),
      include_directories('src/media'),
      include_directories('src/render'),
      include_directories('src/output'),
      include_directories('src/receiver_test'),
    ],
    dependencies: [glib_dep, pipewire_dep, avahi_dep, avahi_glib_dep, threads_dep, m_dep],
    link_with: [
      tdc_session_lib, tdc_receiver_lib, tdc_mdns_lib,
      tdc_output_lib, tdc_device_lib, tdc_media_lib,
      tdc_render_lib, tdc_platform_lib, tdc_core_lib,
    ],
  )
endif

if gtk4_dep.found() and have_ffmpeg and pipewire_dep.found() and avahi_dep.found() and avahi_glib_dep.found()
  python3_prog = find_program('python3', required: true)
  embedded_style_h = custom_target('tdc_embedded_style.h',
    input: 'data/style.css',
    output: 'tdc_embedded_style.h',
    command: [python3_prog, files('scripts/embed_css.py'), '@INPUT@', '@OUTPUT@'],
  )

  tdc_ui_lib = static_library('tdc_ui',
    embedded_style_h,
    'src/ui/theme.c',
    'src/ui/qr_gen.c',
    'src/ui/preview_widget.c',
    'src/ui/app_window.c',
    'src/ui/device_chooser.c',
    'src/ui/capture_page.c',
    'src/ui/devices_page.c',
    'src/ui/settings_page.c',
    'src/ui/diagnostics_page.c',
    'src/ui/receiver_dialog.c',
    include_directories: [inc, include_directories('src/ui', 'src/render', 'src/media')],
    dependencies: [gtk4_dep, glib_dep, gio_dep, cairo_dep, m_dep],
    link_with: [tdc_core_lib, tdc_output_lib, tdc_render_lib, tdc_platform_lib],
  )

  agent_dir = get_option('prefix') / get_option('datadir') / 'tuxdroid-capture' / 'agent'
  pysoname = run_command(python3_prog, '-c',
    'import sysconfig; print(sysconfig.get_config_var("INSTSONAME"))',
    check: true).stdout().strip()
  subdir('src/agent')
  agent_flags = [
    '-DTDC_AGENT_DIR="' + agent_dir + '"',
    '-DTDC_BUILD_AGENT_DIR="' + meson.current_build_dir() / 'src/agent' + '"',
  ]
  agent_inc = [inc, include_directories('src/platform', 'src/ui', 'src/media',
    'src/output', 'src/render', 'src/receiver_test')]
  if get_option('tests')
    agent_fixture = executable('test_agent',
      'tests/test_agent.c', 'src/agent/host.c',
      export_dynamic: true,
      link_args: ['-l:' + pysoname],
      c_args: agent_flags + ['-DAGENT_TEST="' + meson.current_source_dir() / 'tests/agent_e2e.py' + '"'],
      include_directories: agent_inc,
      dependencies: [gtk4_dep, glib_dep, gio_dep, pipewire_dep, threads_dep, m_dep],
      link_with: [tdc_receiver_lib, tdc_output_lib, tdc_platform_lib,
        tdc_audio_ring_lib, tdc_render_lib, tdc_protocol_lib])
    test('mixer-dsp', agent_fixture)
    test('agent-signals', python3_prog, args: files('tests/test_agent_signals.py'))
  endif
  tuxdroid_capture_exe = executable('tuxdroid-capture',
    'src/main.c', 'src/agent/host.c',
    export_dynamic: true,
    link_args: ['-l:' + pysoname],
    c_args: agent_flags,
    include_directories: agent_inc,
    dependencies: [
      gtk4_dep, glib_dep, gio_dep, cairo_dep, pangocairo_dep,
      pipewire_dep, avcodec_dep, avutil_dep, swresample_dep,
      avahi_dep, avahi_glib_dep, threads_dep, m_dep,
    ] + (vulkan_dep.found() ? [vulkan_dep] : []),
    link_with: [
      tdc_ui_lib, tdc_backend_lib, tdc_core_lib, tdc_session_lib,
      tdc_receiver_lib, tdc_mdns_lib, tdc_output_lib, tdc_device_lib,
      tdc_media_lib, tdc_render_lib, tdc_platform_lib, tdc_audio_ring_lib,
      tdc_protocol_lib,
    ] + (vulkan_dep.found() ? [tdc_vk_lib] : []),
    install: true,
  )

  install_data('data/style.css',
    install_dir: get_option('datadir') / 'tuxdroid-capture',
  )
  install_data('data/io.github.wellivea1.TuxDroidCapture.desktop',
    install_dir: get_option('datadir') / 'applications',
  )
  install_data('data/io.github.wellivea1.TuxDroidCapture.metainfo.xml',
    install_dir: get_option('datadir') / 'metainfo',
  )
  install_data('data/icons/hicolor/scalable/apps/io.github.wellivea1.TuxDroidCapture.svg',
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
  )
  install_data('data/icons/hicolor/symbolic/apps/io.github.wellivea1.TuxDroidCapture-symbolic.svg',
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'symbolic' / 'apps',
  )
endif

if get_option('tests')
  test('protocol-v4', executable('test_protocol', 'tests/test_protocol.c',
    include_directories: inc, link_with: [tdc_protocol_lib]))
  test('config-store', executable('test_config_store', 'tests/test_config_store.c',
    include_directories: inc, link_with: [tdc_platform_lib]))
  test('platform-clock-secret', executable('test_platform', 'tests/test_platform.c',
    include_directories: [inc, include_directories('src/platform')], link_with: [tdc_platform_lib]))
  test('platform-process', executable('test_process', 'tests/test_process.c',
    include_directories: [inc, include_directories('src/platform')], link_with: [tdc_platform_lib]))
  test('audio-ring-rt-gate', executable('test_audio_ring', 'tests/test_audio_ring.c',
    include_directories: [inc, include_directories('src/media')], link_with: [tdc_audio_ring_lib], dependencies: [m_dep]))
  test('slate-renderer', executable('test_slate', 'tests/test_slate.c',
    include_directories: [inc, include_directories('src/render')], link_with: [tdc_render_lib]))
  test('preview-mailbox', executable('test_preview_mailbox', 'tests/test_preview_mailbox.c',
    include_directories: inc, link_with: [tdc_render_lib]))
  test('frozen-contracts', executable('test_contracts', 'tests/test_contracts.c',
    include_directories: inc, link_with: [tdc_platform_lib]))
  test('core-pure-domain', executable('test_core_pure', 'tests/test_core_pure.c',
    include_directories: [inc, include_directories('src/device')],
    link_with: [tdc_core_lib, tdc_device_lib, tdc_platform_lib], dependencies: [m_dep]))
  test('core-controller-invariants', executable('test_controller',
    'tests/test_controller.c', 'tests/fake_backend.c',
    include_directories: [inc, include_directories('tests')],
    link_with: [tdc_core_lib, tdc_render_lib, tdc_platform_lib], dependencies: [m_dep]))

  if have_ffmpeg
    test('media-core', executable('test_media_core', 'tests/test_media_core.c',
      include_directories: [inc, include_directories('src/platform'), include_directories('src/media')],
      dependencies: [avcodec_dep, avutil_dep, swresample_dep, m_dep, threads_dep],
      link_with: [tdc_media_lib, tdc_audio_ring_lib, tdc_platform_lib]))
    test('render-and-stream', executable('test_render_and_stream', 'tests/test_render_and_stream.c',
      include_directories: [inc, include_directories('src/media'), include_directories('src/render'), include_directories('src/device')],
      dependencies: [m_dep],
      link_with: [tdc_render_lib, tdc_media_lib, tdc_device_lib, tdc_core_pure_lib, tdc_protocol_lib, tdc_platform_lib]))
  endif

  if pipewire_dep.found()
    test('pipewire-outputs-e2e',
      executable('test_pipewire_outputs', 'tests/test_pipewire_outputs.c',
        include_directories: [
          inc,
          include_directories('src/platform'),
          include_directories('src/media'),
          include_directories('src/render'),
          include_directories('src/output'),
          include_directories('src/receiver_test'),
        ],
        dependencies: [pipewire_dep, m_dep, threads_dep],
        link_with: [tdc_output_lib, tdc_receiver_lib, tdc_platform_lib, tdc_audio_ring_lib, tdc_render_lib, tdc_protocol_lib],
      ),
      timeout: 30,
      is_parallel: false,
    )
  endif

  if have_ffmpeg and pipewire_dep.found()
    test('timed-video', executable('test_timed_video', 'tests/test_timed_video.c',
      include_directories: [inc, include_directories('src/platform'),
        include_directories('src/media'), include_directories('src/render')],
      dependencies: [threads_dep],
      link_with: [tdc_session_lib, tdc_platform_lib]))
    session_e2e_exe = executable('test_session_e2e', 'tests/test_session_e2e.c',
      include_directories: [
        inc,
        include_directories('src/platform'),
        include_directories('src/media'),
        include_directories('src/render'),
        include_directories('src/output'),
        include_directories('src/receiver_test'),
      ],
      dependencies: [avcodec_dep, avutil_dep, swresample_dep, pipewire_dep, m_dep, threads_dep]
        + (vulkan_dep.found() ? [vulkan_dep] : []),
      link_with: [
        tdc_session_lib, tdc_receiver_lib, tdc_output_lib,
        tdc_media_lib, tdc_render_lib, tdc_device_lib,
        tdc_core_lib, tdc_platform_lib, tdc_audio_ring_lib, tdc_protocol_lib,
      ] + (vulkan_dep.found() ? [tdc_vk_lib] : []),
    )
    if glslc_prog.found()
      test('session-delayed-e2e', session_e2e_exe,
        args: [meson.current_build_dir(), '--delay'], depends: shader_spvs,
        timeout: 30, is_parallel: false)
      test('session-preview-e2e', session_e2e_exe,
        args: [meson.current_build_dir(), '--preview'], depends: shader_spvs,
        timeout: 30, is_parallel: false)
      test('session-full-e2e', session_e2e_exe,
        args: [meson.current_build_dir()], depends: shader_spvs, timeout: 30, is_parallel: false)
    else
      test('session-full-e2e', session_e2e_exe, timeout: 30, is_parallel: false)
    endif
  endif

  if have_ffmpeg and pipewire_dep.found() and avahi_dep.found() and avahi_glib_dep.found()
    test('linux-backend-controller-live',
      executable('test_linux_backend_live', 'tests/test_linux_backend_live.c',
        include_directories: [inc, include_directories('src/platform')],
        dependencies: [glib_dep, pipewire_dep, avahi_dep, avahi_glib_dep, m_dep, threads_dep]
          + (vulkan_dep.found() ? [vulkan_dep] : []),
        link_with: [
          tdc_backend_lib, tdc_core_lib, tdc_session_lib, tdc_receiver_lib,
          tdc_mdns_lib, tdc_output_lib, tdc_device_lib, tdc_media_lib,
          tdc_render_lib, tdc_platform_lib, tdc_audio_ring_lib, tdc_protocol_lib,
        ] + (vulkan_dep.found() ? [tdc_vk_lib] : []),
      ),
      timeout: 30,
      is_parallel: false,
    )
  endif

  if vulkan_dep.found()
    vk_test_exe = executable('test_vk_probe', 'tests/test_vk_probe.c',
      include_directories: [inc, include_directories('src/render')],
      dependencies: [vulkan_dep, m_dep],
      link_with: [tdc_vk_lib, tdc_core_lib],
    )
    if glslc_prog.found()
      test('vulkan-gpu-shaders', vk_test_exe, args: [meson.current_build_dir()], depends: shader_spvs)
    else
      test('vulkan-gpu-shaders', vk_test_exe)
    endif
  endif

  if egl_dep.found() and glesv2_dep.found()
    test('egl-gles-fallback', executable('test_gl_probe', 'tests/test_gl_probe.c',
      include_directories: [inc, include_directories('src/render')],
      dependencies: [egl_dep, glesv2_dep],
      link_with: [tdc_gl_lib]))
  endif

  if gtk4_dep.found()
    test('ui-css-and-qr', executable('test_ui_css_qr',
      'tests/test_ui_css_qr.c', 'src/ui/qr_gen.c',
      include_directories: [inc, include_directories('src/ui')],
      dependencies: [gtk4_dep],
      link_with: [tdc_platform_lib]),
      workdir: meson.current_source_dir(),
    )

    if have_ffmpeg and pipewire_dep.found() and avahi_dep.found() and avahi_glib_dep.found()
      test('ui-layout-geometry', executable('test_ui_layout',
        'tests/test_ui_layout.c', 'tests/fake_backend.c',
        include_directories: [inc, include_directories('src/ui'), include_directories('tests')],
        dependencies: [gtk4_dep, glib_dep, gio_dep, cairo_dep, pipewire_dep, m_dep, threads_dep],
        link_with: [tdc_ui_lib, tdc_output_lib, tdc_render_lib, tdc_core_lib, tdc_platform_lib, tdc_audio_ring_lib, tdc_protocol_lib]),
        workdir: meson.current_source_dir(),
        timeout: 30,
      )
    endif
  endif
endif

summary({
  'GTK4 UI': gtk4_dep.found(),
  'PipeWire': pipewire_dep.found(),
  'FFmpeg': have_ffmpeg,
  'Vulkan': vulkan_dep.found(),
  'SPIR-V glslc': glslc_prog.found(),
  'EGL/GLESv2': egl_dep.found() and glesv2_dep.found(),
  'Avahi': avahi_dep.found() and avahi_glib_dep.found(),
  'Android server mode': get_option('android_server'),
}, section: 'Detected Capabilities')
