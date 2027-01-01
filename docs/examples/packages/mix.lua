-- devsweep-package {"format":1,"id":"mix","name":"Mix build","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "mix",
  name = "Mix build",
  version = "1.1.0",
  incremental = true,
  markers = {"mix.exs", "dev"},
  parameters = {folder = "_build"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["mix.exs"] and d.dirs["dev"] then
      return {label = "Mix build", classification = "Build output", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, dirs = {["dev"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["mix.exs"] = true
    return detect(sample, params).score == 60
  end
}
