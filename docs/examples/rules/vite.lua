return {
  api_version = 1,
  incremental = true,
  markers = {"package.json", "vite.config.ts", "vite.config.js", "index.html", "assets"},
  detect = function(d)
    if d.name == "dist" and d.parent_files["package.json"]
        and (d.parent_files["vite.config.ts"] or d.parent_files["vite.config.js"])
        and d.files["index.html"] and d.dirs.assets then
      return "Vite"
    end
  end
}
