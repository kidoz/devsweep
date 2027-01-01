return {
  api_version = 1,
  incremental = true,
  markers = {"package.json", "build-manifest.json", "server"},
  detect = function(d)
    if d.name == ".next" and d.parent_files["package.json"]
        and d.files["build-manifest.json"] and d.dirs.server then
      return "Next.js"
    end
  end
}
