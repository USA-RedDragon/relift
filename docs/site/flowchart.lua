-- Render the Mermaid flowchart subset used in the docs with Graphviz.
-- Each line is one edge. Only quoted labels and node IDs enter the DOT.
local function quote(text)
  return '"' .. text:gsub('\\', '\\\\'):gsub('<br%s*/?>', '\\n') .. '"'
end

local function render(block)
  if not block.classes:includes("mermaid") then
    return
  end
  local direction, body = block.text:match('^flowchart%s+(%u%u)%s*\n(.*)$')
  assert(direction == 'TB' or direction == 'BT' or direction == 'LR' or direction == 'RL',
         'Expected a Mermaid flowchart with direction TB, BT, LR or RL')
  local dot = {
    'digraph {',
    'graph [bgcolor=transparent, rankdir=' .. direction .. ', ranksep=0.36, nodesep=0.18]',
    'node [shape=box, style="rounded,filled", fontname="Arial", fontsize=16, margin="0.1,0.08"]',
    'edge [fontname="Arial", fontsize=15, arrowsize=0.75]',
  }
  local function node(spec)
    local id, label = spec:match('^(%w+)%["([^"]+)"%]$')
    if id then
      table.insert(dot, quote(id) .. ' [label=' .. quote(label) .. ']')
    else
      id = assert(spec:match('^%w+$'), 'Unsupported Mermaid node: ' .. spec)
    end
    return quote(id)
  end
  for line in body:gmatch('[^\n]+') do
    local from, arrow, target = line:match('^%s*(.-)%s+(%-%.?%->)%s*(.-)%s*$')
    assert(from, 'Unsupported Mermaid edge: ' .. line)
    local label, to = target:match('^|"([^"]+)"|%s*(.+)$')
    local style = arrow == '-.->' and 'dashed' or 'solid'
    local src, dst = node(from), node(to or target)
    table.insert(dot, src .. ' -> ' .. dst .. ' [style=' .. style .. ', label=' .. quote(label or '') .. ']')
  end
  table.insert(dot, '}')
  local output = pandoc.pipe('dot', {'-Tsvg'}, table.concat(dot, '\n'))
  local svg = assert(output:match('<svg .-</svg>'), 'Graphviz produced no SVG')
  -- Graphviz restarts its ID sequence for each diagram on the page.
  svg = svg:gsub(' id="[^"]+"', ''):gsub('<svg ', '<svg class="flowchart" ')
  svg = svg:gsub('(%d+)pt"', '%1"', 2)
  return pandoc.RawBlock('html', svg)
end

return render