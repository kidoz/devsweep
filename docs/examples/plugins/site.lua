return {
  api_version = 2,
  id = "site",
  name = "Static site output",
  version = "1.0.0",
  incremental = true,
  markers = {"site.toml", "index.html", "assets"},
  parameters = {folder = "public", require_assets = true, priority = 60},

  detect = function(d, params)
    if d.name == params.folder and d.parent_files["site.toml"] and d.files["index.html"]
        and (d.dirs.assets or not params.require_assets) then
      return {label = "Site output", classification = "Generated site", score = params.priority}
    end
  end,

  test = function(detect, params)
    local d = {
      name = params.folder,
      parent_files = {["site.toml"] = true},
      files = {["index.html"] = true},
      dirs = {assets = true}
    }
    local finding = detect(d, params)
    d.parent_files = {}
    return finding and finding.score == params.priority and finding.score >= 0
        and finding.score <= 100 and detect(d, params) == nil
  end
}
