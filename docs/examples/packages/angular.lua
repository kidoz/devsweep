-- devsweep-package {"format":1,"id":"angular","name":"Angular cache","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "angular",
  name = "Angular cache",
  version = "1.1.0",
  incremental = true,
  markers = {"angular.json", "cache"},
  parameters = {folder = ".angular"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["angular.json"] and d.dirs["cache"] then
      return {label = "Angular cache", classification = "Build cache", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, dirs = {["cache"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["angular.json"] = true
    return detect(sample, params).score == 60
  end
}
