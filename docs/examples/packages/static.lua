-- devsweep-package {"format":1,"id":"static","name":"Static site","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "static",
  name = "Static site",
  version = "1.1.0",
  incremental = true,
  markers = {"site.toml", "index.html"},
  parameters = {folder = "public"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["site.toml"] and d.files["index.html"] then
      return {label = "Site output", classification = "Generated", score = 70}
    end
  end,
  report = function(totals, params)
    local advice = {summary = params.folder .. " outputs found " .. totals.matches}
    if totals.matches > 0 then
      advice.recommendation = "Check your site rebuild instructions before removing any files."
    end
    return advice
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {["site.toml"] = true}, files = {}}
    if detect(sample, params) then return false end
    sample.files["index.html"] = true
    return detect(sample, params).score == 70
  end
}
