-- devsweep-package {"format":1,"id":"zig","name":"Zig cache","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "zig",
  name = "Zig cache",
  version = "1.1.0",
  incremental = true,
  markers = {"build.zig", "o"},
  parameters = {folder = ".zig-cache"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["build.zig"] and d.dirs["o"] then
      return {label = "Zig cache", classification = "Build cache", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, dirs = {["o"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["build.zig"] = true
    return detect(sample, params).score == 60
  end
}
