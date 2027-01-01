return {
  api_version = 1,
  incremental = true,
  markers = {"pubspec.yaml", "package_config.json", "flutter_build"},
  detect = function(d)
    if d.name == ".dart_tool" and d.parent_files["pubspec.yaml"]
        and d.files["package_config.json"] and d.dirs.flutter_build then
      return "Flutter"
    end
  end
}
