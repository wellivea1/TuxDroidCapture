foreach module : ['scene.py', 'mixer.py', 'monitor.py', 'adapter.py', 'native.py', 'signals.py', 'capture.py']
  configure_file(input:module,output:module,copy:true,install_dir:agent_dir)
endforeach
install_data('scene.py', rename: 'tdcctl',
  install_dir: get_option('bindir'), install_mode: 'rwxr-xr-x')
