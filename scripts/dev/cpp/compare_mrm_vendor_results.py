#!/usr/bin/env python
"""Build a self-contained Plotly comparison dashboard for MM/CP MRM validation.

The project is read only: project data is retrieved through the packaged
Streamfind CLI result API. The generated HTML embeds Plotly and its data, and
needs neither a running service nor network access to open.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path
from typing import Any


ROOT = Path(__file__).resolve().parents[3]
DEFAULT_PROJECT = ROOT / "tmp" / "projects" / "validation-mrm-MM-CP-final.sf"
DEFAULT_CLI = ROOT / "tmp" / "packaged_build" / "bin" / "streamfind.exe"
DEFAULT_OUTPUT = (
    ROOT
    / "tmp"
    / "scratch"
    / "vendor-area-comparison"
    / "mrm_vendor_project_comparison.html"
)
DEFAULT_PLOTLY_JS = ROOT / "frontend" / "node_modules" / "plotly.js-dist-min" / "plotly.min.js"
DEFAULT_MM_TXT = Path(
    r"E:\example_files\raw_vendor_files\sciex\validation_mrm"
    r"\261112_MM_R5_7_8_624_JB.txt"
)
DEFAULT_CP_TXT = Path(
    r"E:\example_files\raw_vendor_files\sciex\validation_mrm"
    r"\261204_CP_R1_624_PB.txt"
)

# Vendor transition labels in the supplied report files.
COMPONENT_TARGETS = {
    "CP 140": "cyclophosphamide",
    "IF 154": "ifosfamide",
    "MTX 308": "methotrexate",
    "Eto 229": "etoposide",
    "Gem 112": "gemcitabine",
    "Doc 527": "docetaxel",
    "Pac 569": "paclitaxel",
}

CALIBRATION_COLUMNS = [
    "analysis", "target_id", "normalization", "internal_standard_id", "peak_id",
    "peak_rt", "peak_rt_start", "peak_rt_end", "peak_area", "peak_height",
    "internal_standard_peak_rt", "internal_standard_peak_rt_start",
    "internal_standard_peak_rt_end", "internal_standard_peak_area",
    "internal_standard_peak_height", "calibration_level", "nominal_concentration",
    "concentration_unit", "regression_concentration", "dilution_factor", "response",
    "internal_standard_response", "internal_standard_concentration", "response_ratio",
    "included", "back_calculated_concentration", "residual", "relative_residual",
    "quality_status", "quality_flags",
    "exclusion_reason", "calibration_level_status",
]
QUANTIFICATION_COLUMNS = [
    "analysis", "target_id", "sample_type", "nominal_concentration",
    "dilution_factor", "peak_rt", "peak_rt_start", "peak_rt_end", "peak_area",
    "quantifier_chromatogram_id", "response_metric", "response",
    "calculated_concentration", "final_concentration", "concentration_unit",
    "accuracy_percent", "status", "calibration_range_status", "qc_status", "flags",
    "quality_status", "quality_flags", "qualifier_status", "quantifier_snr",
    "qualifier_snr", "internal_standard_snr", "qualifier_ratio_deviation_percent",
    "rt_error",
    "quality_status", "quality_flags", "qualifier_status", "quantifier_snr",
    "qualifier_snr", "internal_standard_snr", "qualifier_ratio_deviation_percent",
]
MODEL_COLUMNS = [
    "target_id", "model", "weighting", "intercept_mode", "coefficient_0",
    "coefficient_1", "coefficient_2", "coefficient_3", "r_squared",
    "adjusted_r_squared", "rmse", "n_points", "range_min", "range_max",
    "calibration_limit_min", "calibration_limit_max", "fit_status",
    "calibration_acceptance_status", "monotonicity_status", "plugin_status",
    "distinct_levels", "min_replicates_per_level", "max_replicates_per_level",
    "replicate_mode", "replicate_status",
]
ANALYSIS_COLUMNS = ["analysis", "analysis_index", "file_name"]


HTML_TEMPLATE = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>MRM vendor and project comparison</title>
<style>
:root{color-scheme:dark;--bg:#0b1118;--panel:#121b25;--panel2:#172330;--control:#0b121a;--line:#2a3a4b;--text:#e8eef5;--muted:#9aabba;--accent:#59b9ff;--active-bg:#13283a;--active-text:#c6eaff;--chart-bg:#121b25;--chart-paper:#121b25;--chart-grid:#263746;--table-head:#192634;--table-rule:#24313d;--row-hover:#172331;--selection:#4b3b19;--selection-line:#ffbd59;--pill-bg:#26384a;--pill-text:#cfe7ff;--pass-bg:#133d2c;--pass-text:#a8f0ce;--fail-bg:#4a2028;--fail-text:#ffc1c5;--warn-bg:#49381a;--warn-text:#ffdfa0;--green:#42d392;--orange:#ffbd59;--red:#ff6f78}
body[data-theme="light"]{color-scheme:light;--bg:#f3f6fa;--panel:#ffffff;--panel2:#eaf0f6;--control:#ffffff;--line:#c8d3df;--text:#1e2b38;--muted:#5e6d7c;--accent:#0879bd;--active-bg:#dceef9;--active-text:#075b8d;--chart-bg:#ffffff;--chart-paper:#ffffff;--chart-grid:#d6dfe8;--table-head:#e6edf4;--table-rule:#d8e1e9;--row-hover:#eef4f8;--selection:#fff1c8;--selection-line:#d19513;--pill-bg:#dfe9f2;--pill-text:#29445b;--pass-bg:#d9f1e4;--pass-text:#17613b;--fail-bg:#f7dfe1;--fail-text:#8c2831;--warn-bg:#fff0d2;--warn-text:#76500a;--green:#16804b;--orange:#a96600;--red:#b83845}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:14px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
main{padding:20px clamp(12px,2vw,30px) 36px;max-width:1900px;margin:auto}
.panel{background:var(--panel);border:1px solid var(--line);border-radius:9px}
.controls{display:flex;flex-wrap:wrap;gap:12px;align-items:end;padding:14px;margin-bottom:14px}
label{display:grid;gap:4px;color:var(--muted);font-size:12px}select,input{font:inherit;color:var(--text);background:var(--control);border:1px solid var(--line);border-radius:6px;padding:8px 10px;min-width:145px}
input[type=search]{min-width:min(330px,75vw)}.check{display:flex;align-items:center;gap:7px;padding:8px 0}.check input{min-width:auto}
.mode-control{display:grid;gap:4px;color:var(--muted);font-size:12px}.mode-buttons{display:flex;gap:4px}
.mode-buttons button{font:inherit;color:var(--text);background:var(--control);border:1px solid var(--line);border-radius:6px;padding:8px 10px;cursor:pointer}
.mode-buttons button.active{border-color:var(--accent);color:var(--active-text);background:var(--active-bg)}.mode-buttons button:disabled{opacity:.45;cursor:not-allowed}
.tabs{display:flex;gap:6px;margin:0 0 14px}.tabs button{border:1px solid var(--line);border-radius:6px;background:var(--panel2);color:var(--text);padding:8px 13px;cursor:pointer}
.tabs button.active{border-color:var(--accent);color:var(--active-text);background:var(--active-bg)}
.dashboard-tabs{display:flex;gap:8px;align-items:center;border-bottom:1px solid var(--line);margin:0 0 16px;padding:0 0 10px}
.dashboard-tabs button{border:1px solid var(--line);border-radius:7px;background:var(--panel2);color:var(--muted);padding:10px 16px;font:inherit;font-weight:650;cursor:pointer}
.dashboard-tabs button.active{border-color:var(--accent);background:var(--active-bg);color:var(--active-text)}
.dashboard-tabs .theme-toggle{margin-left:auto;color:var(--text);white-space:nowrap}
.dashboard-view[hidden]{display:none!important}
.plots-row{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px;margin-bottom:14px}
.panel{padding:15px;min-width:0}.panel h2{margin:0 0 10px;font-size:16px}.sub{color:var(--muted);font-size:12px;margin:0 0 12px}
.square-plot{width:100%;aspect-ratio:1/1;min-width:0;background:var(--chart-bg);cursor:crosshair}
.model-list{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:12px}.model{padding:12px;border:1px solid var(--line);border-radius:6px;background:var(--panel2);min-width:0}
.model strong{display:block;color:var(--text)}.model span{display:inline-block;color:var(--muted);margin:4px 12px 0 0;font-size:12px}
.model-plot{height:420px;min-width:0;margin-top:8px}
.table-panel{padding:0;overflow:hidden}.table-top{padding:14px 15px;border-bottom:1px solid var(--line);display:flex;justify-content:space-between;gap:12px;align-items:center}
.table-wrap{overflow:auto;max-height:65vh}table{border-collapse:collapse;width:100%;min-width:1500px;font-variant-numeric:tabular-nums}
th,td{padding:8px 10px;border-bottom:1px solid var(--table-rule);text-align:right;white-space:nowrap}th{position:sticky;top:0;background:var(--table-head);color:var(--text);z-index:1;font-size:12px}
th:first-child,td:first-child,th:nth-child(2),td:nth-child(2),th:nth-child(3),td:nth-child(3),th:nth-child(4),td:nth-child(4){text-align:left}
tbody tr:hover{background:var(--row-hover)}.pill{display:inline-block;padding:2px 7px;border-radius:99px;background:var(--pill-bg);color:var(--pill-text);font-size:11px}
tbody tr.selected-row td{background:var(--selection)!important;box-shadow:inset 0 1px var(--selection-line),inset 0 -1px var(--selection-line)}
.pill.pass{background:var(--pass-bg);color:var(--pass-text)}.pill.fail{background:var(--fail-bg);color:var(--fail-text)}.pill.warn{background:var(--warn-bg);color:var(--warn-text)}
.muted{color:var(--muted)}.empty{text-align:center!important;padding:34px;color:var(--muted)}
.footer{margin-top:12px;color:var(--muted);font-size:12px}
@media(max-width:900px){.plots-row{grid-template-columns:minmax(0,1fr)}}
@media(max-width:1200px){.model-list{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-width:700px){.model-list{grid-template-columns:1fr}}
@media(max-width:700px){.dashboard-tabs{flex-wrap:wrap}.dashboard-tabs .theme-toggle{margin-left:auto}}
@media(max-width:520px){.controls{align-items:stretch}.controls label{flex:1}.controls select{width:100%}.dashboard-tabs .theme-toggle{padding:8px 10px}}
</style>
</head>
<body data-theme="dark">
<main>
<nav class="dashboard-tabs" aria-label="Dashboard section">
 <button class="active" data-view="comparison">Results comparison</button><button data-view="models">Calibration models</button>
 <button id="themeToggle" class="theme-toggle" type="button" aria-pressed="false" aria-label="Switch to light mode" title="Switch to light mode"><span id="themeIcon" aria-hidden="true">☼</span> <span id="themeLabel">Light mode</span></button>
</nav>
<section id="comparisonView" class="dashboard-view">
<nav class="tabs" aria-label="Sample class">
 <button class="active" data-category="all">All</button><button data-category="calibration">Calibration</button>
 <button data-category="qc">QC</button><button data-category="samples">Samples</button><button data-category="blank">Blanks</button>
</nav>
<section class="panel controls">
 <label>Compound<select id="compound"><option value="">All compounds</option></select></label>
 <label>Comparison metric<select id="metric"><option value="area">Peak area</option><option value="rt">Retention time (s)</option><option value="reportable" selected>Reportable concentration</option><option value="concentration">Calculated concentration</option></select></label>
 <div class="mode-control"><span>Bar values</span><div class="mode-buttons" role="group" aria-label="Error bar value mode"><button id="relativeMode" type="button" aria-pressed="true" class="active" title="Percent mode is unavailable for retention time.">Percent</button><button id="absoluteMode" type="button" aria-pressed="false">Difference</button></div></div>
 <label>Search<input id="search" type="search" placeholder="Sample, analysis, compound…"></label>
 <label class="check"><input id="matchedOnly" type="checkbox"> Matched rows only</label>
 <label class="check" title="Show rows with passing Streamfind peak quality. Calibration rows must also be included in the fit."><input id="qualityOnly" type="checkbox"> Quality passed only</label>
 <label class="check"><input id="includeBelowLimit" type="checkbox"> Include below-limit sample bars</label>
</section>
<section class="plots-row">
 <article class="panel"><h2 id="chartTitle">Vendor vs project: peak area</h2>
 <div id="chart" class="square-plot" role="img" aria-label="Interactive vendor versus project comparison chart"></div>
 </article>
 <article class="panel"><h2 id="errorTitle">Peak area percent error</h2>
 <div id="errorChart" class="square-plot" role="img" aria-label="Interactive difference by comparison row"></div>
 </article>
</section>
<section class="panel table-panel">
 <div class="table-top"><div><h2 style="margin:0">Row comparison</h2><span class="sub" id="visibleRows"></span></div><span class="pill">Selected peak RT in seconds</span></div>
 <div class="table-wrap"><table><thead><tr>
 <th>Class</th><th>Compound</th><th>Vendor sample</th><th>Project analysis</th><th>Nominal / actual</th>
 <th>Vendor area</th><th>Project area</th><th>Area Δ%</th><th>Vendor selected RT (s)</th><th>Project selected RT (s)</th><th>RT Δ (s)</th>
 <th>Vendor calculated</th><th>Project calculated</th><th>Project reportable</th><th>Conc. Δ%</th><th>Vendor QC acceptance</th><th>Project QC</th><th>Project status</th><th>Quality</th><th>Quality flags</th><th>Quantifier S/N</th><th>RT error vs method (s)</th><th>Used</th>
 </tr></thead><tbody id="rows"></tbody></table></div>
</section>
</section>
<section id="modelsView" class="dashboard-view" hidden>
 <article class="panel"><h2>Calibration models</h2><p class="sub">The project curve uses its published model equation. Vendor markers use nominal concentration and reported area. The dashed line connects medians of vendor-used calibrators at each nominal level. Hover for calculated concentrations and acceptance. Vendor model coefficients are unavailable.</p><div class="model-list" id="models"></div></article>
</section>
</main>
<script>__PLOTLY_JS__</script>
<script id="payload" type="application/json">__DATA__</script>
<script>
"use strict";
const data=JSON.parse(document.getElementById("payload").textContent),rows=data.rows||[],models=data.models||[],calibrationPoints=data.calibration_points||[];
let category="all";const barModes={area:"relative",rt:"absolute",concentration:"absolute",reportable:"absolute"};
let modelPlotsRendered=false,modelPlotsTheme=null;
const num=v=>Number.isFinite(Number(v))&&v!==null&&v!==""?Number(v):null;
const fmt=(v,d=4)=>{const n=num(v);return n===null?"—":new Intl.NumberFormat(undefined,{maximumFractionDigits:d}).format(n)};
const esc=v=>String(v??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
function plotTheme(){
 const light=document.body.dataset.theme==="light";
 return light?{
  paper:"#ffffff",plot:"#ffffff",modelPanel:"#eaf0f6",text:"#243342",muted:"#657585",grid:"#d6dfe8",axis:"#718191",diagonal:"#718191",markerLine:"#ffffff",
  categories:{calibration:"#0879bd",qc:"#a96600",samples:"#16804b",blank:"#9564a6"},included:"#16804b",excluded:"#a96600",modelCurve:"#7d3c98",vendor:"#086da8"
 }:{
  paper:"#121b25",plot:"#121b25",modelPanel:"#172330",text:"#d2dce6",muted:"#9aabba",grid:"#263746",axis:"#d7e2ed",diagonal:"#d7e2ed",markerLine:"#091019",
  categories:{calibration:"#59b9ff",qc:"#ffbd59",samples:"#42d392",blank:"#c792ea"},included:"#42d392",excluded:"#ffbd59",modelCurve:"#c792ea",vendor:"#59b9ff"
 };
}
function median(values){
 const sorted=values.filter(Number.isFinite).sort((a,b)=>a-b);
 if(!sorted.length)return null;
 const middle=Math.floor(sorted.length/2);
 return sorted.length%2?sorted[middle]:(sorted[middle-1]+sorted[middle])/2;
}
function buildCalibrationLimits(){
 const groups=new Map();
 for(const r of rows){
  if(r.category!=="calibration"||r.vendor_used!==true)continue;
  const concentration=num(r.actual_concentration),area=num(r.vendor_area);
  if(concentration===null||concentration<=0)continue;
  const key=String(r.branch||"")+"|"+String(r.target_id||"");
  if(!groups.has(key))groups.set(key,[]);
  groups.get(key).push({concentration,area});
 }
 const limits=new Map();
 for(const [key,levels] of groups){
  const concentrationFloor=Math.min(...levels.map(level=>level.concentration));
  const tolerance=Math.max(1e-12,Math.abs(concentrationFloor)*1e-8);
  const areaFloor=median(levels.filter(level=>Math.abs(level.concentration-concentrationFloor)<=tolerance&&level.area!==null&&level.area>0).map(level=>level.area));
  limits.set(key,{concentration:concentrationFloor,area:areaFloor});
 }
 return limits;
}
const calibrationLimits=buildCalibrationLimits();
function belowCalibrationLimit(row,metric,value){
 if(row.category!=="samples"||metric==="rt")return false;
 const key=String(row.branch||"")+"|"+String(row.target_id||""),limits=calibrationLimits.get(key);
 const floor=limits&&(metric==="area"?limits.area:limits.concentration),reference=num(value);
 return floor!==null&&floor!==undefined&&reference!==null&&reference>0&&reference<floor;
}
function selected(){
 const compound=document.getElementById("compound").value,q=document.getElementById("search").value.trim().toLowerCase(),matched=document.getElementById("matchedOnly").checked,quality=document.getElementById("qualityOnly").checked;
 return rows.filter(r=>(category==="all"||r.category===category)&&(!compound||r.target_id===compound)&&(!matched||r.project_matched)&&(!quality||(r.project_matched&&r.project_quality_status==="pass"&&(r.category!=="calibration"||r.project_included===true)))&&(!q||[r.compound,r.sample_name,r.analysis,r.target_id,r.sample_type].join(" ").toLowerCase().includes(q)));
}
function update(){
 const filtered=selected(),metric=document.getElementById("metric").value;
 const mode=barModes[metric],relativeButton=document.getElementById("relativeMode"),absoluteButton=document.getElementById("absoluteMode"),belowLimitToggle=document.getElementById("includeBelowLimit");
 relativeButton.disabled=metric==="rt";
 relativeButton.classList.toggle("active",mode==="relative");relativeButton.setAttribute("aria-pressed",String(mode==="relative"));
 absoluteButton.classList.toggle("active",mode==="absolute");absoluteButton.setAttribute("aria-pressed",String(mode==="absolute"));
 belowLimitToggle.disabled=mode!=="relative";
 document.getElementById("visibleRows").textContent=filtered.length.toLocaleString()+" rows shown";
 document.getElementById("chartTitle").textContent="Vendor vs project: "+({area:"peak area",rt:"retention time",concentration:"calculated concentration",reportable:"reportable concentration"}[metric]);
 drawTable(filtered);drawChart(filtered,metric,mode,belowLimitToggle.checked);
}
function drawChart(items,metric,mode,includeBelowLimit){
 const chart=document.getElementById("chart");
 const errorChart=document.getElementById("errorChart");
 const theme=plotTheme(),colors=theme.categories;
 const get=(r,side)=>metric==="area"?r[side+"_area"]:metric==="rt"?r[side+"_rt_seconds"]:
  metric==="reportable"&&side==="project"?r.project_reportable_concentration:r[side+"_concentration"];
 const pairedPoints=items.map(r=>({r:r,x:get(r,"vendor"),y:get(r,"project")})).filter(p=>{
  const vendorValue=num(p.x);
  const projectPeakMissing=/peak[ _-]*not[ _-]*found/i.test(String(p.r.project_status||""));
  return vendorValue!==null&&vendorValue!==0&&num(p.y)!==null&&!projectPeakMissing;
 }).map(p=>({...p,barValue:mode==="relative"?(p.y-p.x)/Math.abs(p.x)*100:p.y-p.x,
  barUnit:mode==="relative"?"%":metric==="rt"?"s":["concentration","reportable"].includes(metric)?String(p.r.concentration_unit||""):""}));
 const applyBelowLimit=mode==="relative"&&metric!=="rt";
 const points=pairedPoints.filter(p=>!applyBelowLimit||includeBelowLimit||!belowCalibrationLimit(p.r,metric,p.x))
  .map((p,index)=>({...p,index:index+1}));
 const xLabel=metric==="area"?"Vendor area":metric==="rt"?"Vendor selected peak RT (s)":"Vendor calculated concentration";
 const yLabel=metric==="area"?"Project area":metric==="rt"?"Project selected peak RT (s)":metric==="reportable"?"Project reportable concentration":"Project calculated concentration";
 const metricLabel=metric==="area"?"Peak area":metric==="rt"?"Selected RT":metric==="reportable"?"Reportable concentration":"Calculated concentration";
 const concentrationUnits=Array.from(new Set(pairedPoints.map(p=>String(p.r.concentration_unit||"").trim()).filter(Boolean)));
 const differenceLabel=metric==="rt"?"Retention time difference (s)":["concentration","reportable"].includes(metric)?
  "Concentration difference ("+(concentrationUnits.length===1?concentrationUnits[0]:concentrationUnits.length?"row units":"unit unavailable")+")":"Peak area difference";
 const barTitle=mode==="relative"?metricLabel+" percent error":differenceLabel;
 document.getElementById("errorTitle").textContent=barTitle;
 const categories=[{key:"calibration",name:"Calibration"},{key:"qc",name:"QC"},{key:"samples",name:"Samples"},{key:"blank",name:"Blanks"}];
 const customData=p=>[p.r.row_id,p.r.branch,p.r.compound||p.r.target_id,p.r.sample_name,p.r.analysis,p.r.sample_type,
  fmt(p.r.vendor_area,6),fmt(p.r.project_area,6),fmt(p.r.area_difference_percent,4)+"%",
  fmt(p.r.vendor_rt_seconds,4),fmt(p.r.project_rt_seconds,4),fmt(p.r.rt_difference_seconds,4),
  fmt(p.r.vendor_concentration,6),fmt(p.r.project_concentration,6),fmt(p.r.concentration_difference_percent,4)+"%",
  p.r.project_status||"—",p.r.vendor_index,p.r.concentration_unit||"",fmt(p.x,6),fmt(p.y,6),
  fmt(p.barValue,mode==="relative"?4:6),p.barUnit].map(esc);
 const hover=(name,bar=false)=>"<b>%{customdata[2]}</b> · %{customdata[3]}<br>Class: "+name+
  " · Branch: %{customdata[1]}<br>Sample type: %{customdata[5]}<br>Analysis: %{customdata[4]}<br>Vendor report row: %{customdata[16]}<br>"+
  (bar?metricLabel+" vendor / Streamfind: %{customdata[18]} / %{customdata[19]}<br>"+barTitle+": %{customdata[20]} %{customdata[21]}<br>":xLabel+": %{x:.6g}<br>"+yLabel+": %{y:.6g}<br>")+
  "Area vendor / Streamfind / Δ: %{customdata[6]} / %{customdata[7]} / %{customdata[8]}<br>"+
  "Selected RT vendor / Streamfind / Δ (s): %{customdata[9]} / %{customdata[10]} / %{customdata[11]}<br>"+
  "Concentration vendor / Streamfind / Δ: %{customdata[12]} / %{customdata[13]} / %{customdata[14]} %{customdata[17]}<br>"+
  "Project status: %{customdata[15]}<extra>Click to locate this row</extra>";
 if(!pairedPoints.length){
  const emptyLayout={autosize:true,paper_bgcolor:theme.paper,plot_bgcolor:theme.plot,font:{color:theme.text},
   margin:{l:70,r:24,t:30,b:60},xaxis:{title:xLabel},yaxis:{title:yLabel},
   annotations:[{text:"No paired project values for this metric in this selection.",showarrow:false,font:{size:16,color:theme.muted}}]};
  Promise.all([Plotly.react(chart,[],emptyLayout,{responsive:true,displaylogo:false}),
   Plotly.react(errorChart,[],emptyLayout,{responsive:true,displaylogo:false})]).then(()=>{bindDotToRow(chart);bindDotToRow(errorChart);});
  return;
 }
 let lo=Math.min(...pairedPoints.flatMap(p=>[p.x,p.y])),hi=Math.max(...pairedPoints.flatMap(p=>[p.x,p.y]));
 if(lo===hi){const pad=Math.abs(lo)*.08||1;lo-=pad;hi+=pad;}else{const pad=(hi-lo)*.06;lo-=pad;hi+=pad;}
 const comparisonTraces=categories.map(group=>{
  const subset=pairedPoints.filter(p=>p.r.category===group.key);
  if(!subset.length)return null;
  return {type:"scatter",mode:"markers",name:group.name,x:subset.map(p=>p.x),y:subset.map(p=>p.y),
   customdata:subset.map(customData),
   marker:{color:colors[group.key],size:9,opacity:.88,line:{color:theme.markerLine,width:1}},
   hovertemplate:hover(group.name)};
 }).filter(Boolean);
 const maxError=points.length?Math.max(...points.map(p=>Math.abs(p.barValue))):0,errorLimit=maxError?maxError*1.08:1;
 const errorTraces=categories.map(group=>{
  const subset=points.filter(p=>p.r.category===group.key);
  if(!subset.length)return null;
  return {type:"bar",name:group.name,x:subset.map(p=>p.index),y:subset.map(p=>p.barValue),customdata:subset.map(customData),
   marker:{color:colors[group.key],opacity:.88,line:{color:theme.markerLine,width:.5}},
   hovertemplate:hover(group.name,true),width:.84};
 }).filter(Boolean);
 const commonLayout={autosize:true,paper_bgcolor:theme.paper,plot_bgcolor:theme.plot,font:{color:theme.text,family:"system-ui, sans-serif"},
  hovermode:"closest",clickmode:"event+select",showlegend:true,legend:{orientation:"h",y:-.24,x:0}};
 const comparisonLayout={...commonLayout,margin:{l:88,r:30,t:26,b:98},
  xaxis:{title:{text:xLabel},range:[lo,hi],gridcolor:theme.grid,zerolinecolor:theme.axis,zeroline:false,automargin:true},
  yaxis:{title:{text:yLabel},range:[lo,hi],gridcolor:theme.grid,zerolinecolor:theme.axis,zeroline:false,automargin:true,scaleanchor:"x",scaleratio:1},
  shapes:[{type:"line",xref:"x",yref:"y",x0:lo,x1:hi,y0:lo,y1:hi,line:{color:theme.diagonal,width:1,dash:"dash"},opacity:.72}]};
 const errorLayout={...commonLayout,margin:{l:82,r:24,t:26,b:94},barmode:"overlay",
  xaxis:{title:{text:"Comparison rows (hover or click bars for details)"},showticklabels:false,showgrid:false,zeroline:false},
  yaxis:{title:{text:mode==="relative"?"Percentage error (%)":differenceLabel},range:[-errorLimit,errorLimit],ticksuffix:mode==="relative"?"%":"",gridcolor:theme.grid,zeroline:true,zerolinecolor:theme.axis,zerolinewidth:2,automargin:true},
  annotations:points.length?[]:[{text:"No eligible percentage-error bars. Enable below-limit sample bars to inspect suppressed values.",showarrow:false,font:{size:14,color:theme.muted}}]};
 Promise.all([Plotly.react(chart,comparisonTraces,comparisonLayout,{responsive:true,displaylogo:false,scrollZoom:true}),
  Plotly.react(errorChart,errorTraces,errorLayout,{responsive:true,displaylogo:false,scrollZoom:true})])
  .then(()=>{bindDotToRow(chart);bindDotToRow(errorChart);});
}
function bindDotToRow(chart){
 if(chart.__rowLinkBound)return;
 chart.on("plotly_click",event=>{
  const rowId=event.points&&event.points[0]&&event.points[0].customdata&&event.points[0].customdata[0];
  if(!rowId)return;
  const row=document.getElementById("row-"+rowId);
  if(!row)return;
  document.querySelectorAll("tr.selected-row").forEach(item=>item.classList.remove("selected-row"));
  row.classList.add("selected-row");
  row.scrollIntoView({behavior:"smooth",block:"center"});
 });
 chart.__rowLinkBound=true;
}
function pill(value){
 if(value===null||value===undefined||value==="")return '<span class="muted">—</span>';
 const v=String(value),cl=/pass|included|true/i.test(v)?"pass":/fail|excluded|false/i.test(v)?"fail":/above|out_of_range|warning/i.test(v)?"warn":"";
 return '<span class="pill '+cl+'">'+esc(v)+'</span>';
}
function drawTable(items){
 const body=document.getElementById("rows");
 if(!items.length){body.innerHTML='<tr><td class="empty" colspan="18">No rows match these filters.</td></tr>';return;}
 const limit=1200,shown=items.slice(0,limit);
 body.innerHTML=shown.map(r=>'<tr id="row-'+esc(r.row_id)+'"><td>'+pill(({calibration:"Calibration",qc:"QC",samples:"Sample",blank:"Blank"})[r.category]||r.category)+'</td>'+
 '<td>'+esc(r.compound||r.target_id)+'</td><td>'+esc(r.sample_name)+'</td><td title="'+esc(r.analysis)+'">'+esc(r.analysis||"—")+'</td>'+
 '<td>'+fmt(r.actual_concentration,5)+' '+esc(r.concentration_unit||"")+'</td><td>'+fmt(r.vendor_area,5)+'</td><td>'+fmt(r.project_area,5)+'</td><td>'+fmt(r.area_difference_percent,3)+'%</td>'+
 '<td>'+fmt(r.vendor_rt_seconds,4)+'</td><td>'+fmt(r.project_rt_seconds,4)+'</td><td>'+fmt(r.rt_difference_seconds,4)+'</td>'+
 '<td>'+fmt(r.vendor_concentration,5)+'</td><td>'+fmt(r.project_concentration,5)+'</td><td>'+fmt(r.project_reportable_concentration,5)+'</td><td>'+fmt(r.concentration_difference_percent,3)+'%</td>'+
 '<td>'+pill(r.vendor_acceptance)+'</td><td>'+pill(r.project_qc_status)+'</td><td>'+pill(r.project_status)+'</td><td>'+pill(r.project_quality_status)+'</td><td>'+esc(r.project_quality_flags||"—")+'</td><td>'+fmt(r.project_quantifier_snr,2)+'</td><td>'+fmt(r.project_rt_error_seconds,3)+'</td><td>'+pill(r.vendor_used)+'</td></tr>').join("");
 if(items.length>limit)body.insertAdjacentHTML("beforeend",'<tr><td colspan="18" class="empty">Showing first '+limit.toLocaleString()+' of '+items.length.toLocaleString()+' filtered rows. Narrow the filters to inspect more.</td></tr>');
}
function modelEquation(m){
 const name=String(m.model||"").toLowerCase();
 if(name==="linear"||name==="linear_through_zero")return "y = c₀ + c₁x";
 if(name==="mean_response_factor")return "y = c₁x";
 if(name==="quadratic")return "y = c₀ + c₁x + c₂x²";
 if(name==="power")return "y = c₀xᶜ¹";
 if(name==="wagner")return "y = exp(c₀ + c₁ ln(x) + c₂ ln(x)²)";
 if(name==="hill")return "y = (c₀ + c₁xᶜ³) / (c₂ + xᶜ³)";
 return "Model equation unavailable";
}
function predictCalibrationResponse(m,x){
 const c0=num(m.coefficient_0),c1=num(m.coefficient_1),c2=num(m.coefficient_2),c3=num(m.coefficient_3);
 if(c0===null||c1===null)return null;
 const name=String(m.model||"").toLowerCase();let value=null;
 if(name==="linear"||name==="linear_through_zero")value=c0+c1*x;
 else if(name==="mean_response_factor")value=c1*x;
 else if(name==="quadratic"){if(c2===null)return null;value=c0+c1*x+c2*x*x;}
 else if(name==="power"){if(x<=0)return null;value=c0*Math.pow(x,c1);}
 else if(name==="wagner"){
  if(x<=0||c2===null)return null;
  const logX=Math.log(x),logY=c0+c1*logX+c2*logX*logX;value=Math.exp(logY);
 }
 else if(name==="hill"){
  if(x<0||c2===null||c3===null)return null;
  const xPower=x===0?0:Math.pow(x,c3),denominator=c2+xPower;
  if(denominator===0)return null;value=(c0+c1*xPower)/denominator;
 }
 return Number.isFinite(value)?value:null;
}
function renderModels(){
 const el=document.getElementById("models");
 if(!models.length){el.innerHTML='<p class="muted">No calibration model table was published.</p>';return;}
 el.innerHTML=models.map((m,index)=>{
  const observations=calibrationPoints.filter(p=>p.branch===m.branch&&p.target_id===m.target_id);
  const included=new Set(observations.filter(p=>p.included===true).map(p=>p.analysis));
  const vendorCal=rows.filter(r=>r.branch===m.branch&&r.target_id===m.target_id&&r.category==="calibration");
  const shared=vendorCal.filter(r=>r.vendor_used===true&&included.has(r.analysis));
  const differences=shared.map(r=>{
   const vendor=num(r.vendor_concentration),project=num(r.project_concentration);
   return vendor!==null&&vendor!==0&&project!==null?Math.abs((project/vendor-1)*100):null;
  }).filter(v=>v!==null);
  const selectionDisagreements=vendorCal.filter(r=>r.vendor_used!==null&&
   (r.vendor_used===true)!==included.has(r.analysis)).length;
  return '<div class="model"><strong>'+esc(m.compound||m.target_id)+' <span class="pill">'+esc(m.branch||"")+'</span></strong>'+
   '<span>Model: '+esc(m.model||"—")+'</span><span>Normalization: '+esc(m.normalization||"none")+'</span>'+
   '<span>Weighting: '+esc(m.weighting||"none")+'</span><span>R²: '+fmt(m.r_squared,6)+'</span>'+
   '<span>Adjusted R²: '+fmt(m.adjusted_r_squared,6)+'</span><span>RMSE: '+fmt(m.rmse,6)+'</span>'+
   '<span>Fit points: '+fmt(m.n_points,0)+' / observations: '+observations.length.toLocaleString()+'</span>'+
   '<span>Range: '+fmt(m.range_min,5)+'–'+fmt(m.range_max,5)+' '+esc(m.concentration_unit||"")+'</span>'+
   '<span>Acceptance: '+esc(m.calibration_acceptance_status||"—")+'</span><span>Equation: '+esc(modelEquation(m))+'</span>'+
   '<span>Shared used calibrators: '+fmt(shared.length,0)+'</span><span>Median absolute back-calculation Δ: '+fmt(median(differences),2)+'%</span>'+
   '<span>Calibrator use disagreements: '+fmt(selectionDisagreements,0)+'</span>'+
   '<div id="model-plot-'+index+'" class="model-plot" role="img" aria-label="Calibration curve for '+esc(m.compound||m.target_id)+'"></div></div>';
 }).join("");
}
function drawCalibrationPlot(m,index){
 const element=document.getElementById("model-plot-"+index);if(!element)return;
 const theme=plotTheme();
 const observations=calibrationPoints.filter(p=>p.branch===m.branch&&p.target_id===m.target_id);
 const valid=observations.filter(p=>num(p.regression_concentration)!==null&&num(p.model_response)!==null);
 const unit=String(m.concentration_unit||""),responseName=m.normalization==="internal_standard"?"Response ratio":"Response";
 const observationData=p=>[
  p.analysis,fmt(p.calibration_level,0),fmt(p.nominal_concentration,6),fmt(p.regression_concentration,6),
  fmt(p.model_response,6),p.normalization,p.internal_standard_id||"—",fmt(p.peak_id,0),fmt(p.peak_rt,4),
  fmt(p.peak_rt_start,4),fmt(p.peak_rt_end,4),fmt(p.peak_area,6),fmt(p.peak_height,6),
  fmt(p.response,6),fmt(p.internal_standard_response,6),fmt(p.internal_standard_concentration,6),
  fmt(p.response_ratio,6),String(p.included),fmt(p.back_calculated_concentration,6),fmt(p.residual,6),
  fmt(p.relative_residual,4)+"%",p.exclusion_reason||"—",p.calibration_level_status||"—"
 ].map(esc);
 const pointHover="<b>Calibration observation</b><br>Analysis: %{customdata[0]}<br>Level: %{customdata[1]}<br>Nominal concentration: %{customdata[2]} "+esc(unit)+
  "<br>Regression concentration: %{customdata[3]} "+esc(unit)+"<br>Model response: %{customdata[4]}<br>Normalization: %{customdata[5]}<br>Internal standard: %{customdata[6]}<br>"+
  "Peak ID: %{customdata[7]}<br>Peak RT / integration start / end: %{customdata[8]} / %{customdata[9]} / %{customdata[10]} s<br>Peak area / height: %{customdata[11]} / %{customdata[12]}<br>"+
  "Raw response / internal-standard response / IS concentration: %{customdata[13]} / %{customdata[14]} / %{customdata[15]}<br>Response ratio: %{customdata[16]}<br>Included in fit: %{customdata[17]}<br>"+
  "Back-calculated concentration: %{customdata[18]} "+esc(unit)+"<br>Residual: %{customdata[19]}<br>Relative residual: %{customdata[20]}<br>Exclusion reason: %{customdata[21]}<br>Level status: %{customdata[22]}<extra></extra>";
 const traces=[];
 for(const group of [{included:true,name:"Included calibrators",color:theme.included,symbol:"circle"},{included:false,name:"Excluded calibrators",color:theme.excluded,symbol:"circle-open"}]){
  const subset=valid.filter(p=>(p.included===true)===group.included);
  if(!subset.length)continue;
  traces.push({type:"scatter",mode:"markers",name:group.name,x:subset.map(p=>p.regression_concentration),y:subset.map(p=>p.model_response),
   customdata:subset.map(observationData),marker:{color:group.color,size:9,symbol:group.symbol,line:{color:group.color,width:1.2}},
   hovertemplate:pointHover});
 }
 const vendorPoints=rows.filter(r=>r.category==="calibration"&&r.branch===m.branch&&r.target_id===m.target_id)
  .map(r=>({r,x:num(r.actual_concentration),y:m.normalization==="internal_standard"?num(r.vendor_response_ratio):num(r.vendor_area)}))
  .filter(p=>p.x!==null&&p.y!==null&&p.x>=0&&p.y>=0)
  .sort((a,b)=>a.x-b.x);
 const vendorPointData=p=>[p.r.sample_name,p.r.analysis,fmt(p.r.actual_concentration,6),fmt(p.r.vendor_concentration,6),fmt(p.y,6),
  fmt(p.r.vendor_rt_seconds,4),fmt(p.r.vendor_accuracy_percent,4),String(p.r.vendor_used),String(p.r.vendor_reportable),p.r.vendor_index].map(esc);
 for(const group of [{used:true,name:"Vendor reported calibrators (used)",color:theme.vendor,symbol:"square"},
  {used:false,name:"Vendor reported calibrators (not used)",color:theme.excluded,symbol:"square-open"}]){
  const subset=vendorPoints.filter(p=>p.r.vendor_used===group.used);
  if(!subset.length)continue;
  traces.push({type:"scatter",mode:"markers",name:group.name,x:subset.map(p=>p.x),y:subset.map(p=>p.y),
   customdata:subset.map(vendorPointData),marker:{color:group.color,size:7,symbol:group.symbol,line:{color:group.color,width:1.1}},
   hovertemplate:"<b>Vendor calibration report</b><br>Sample: %{customdata[0]}<br>Analysis: %{customdata[1]}<br>Nominal concentration: %{customdata[2]} "+esc(unit)+
    "<br>Vendor calculated concentration: %{customdata[3]} "+esc(unit)+"<br>Vendor response: %{customdata[4]}<br>Vendor RT: %{customdata[5]} s<br>Vendor accuracy: %{customdata[6]}%<br>Used / reportable: %{customdata[7]} / %{customdata[8]}<br>Report row: %{customdata[9]}<extra></extra>"});
 }
 const usedVendorPoints=vendorPoints.filter(p=>p.r.vendor_used===true),vendorLevels=new Map();
 for(const point of usedVendorPoints){
  const nominal=num(point.r.actual_concentration);if(nominal===null)continue;
  const key=nominal.toPrecision(12);
  if(!vendorLevels.has(key))vendorLevels.set(key,{nominal,points:[]});
  vendorLevels.get(key).points.push(point);
 }
 const vendorCurve=[...vendorLevels.values()].map(level=>({
  nominal:level.nominal,x:median(level.points.map(p=>p.x)),y:median(level.points.map(p=>p.y)),count:level.points.length
 })).filter(point=>point.x!==null&&point.y!==null).sort((a,b)=>a.x-b.x);
 if(vendorCurve.length>1){
  traces.push({type:"scatter",mode:"lines+markers",name:"Vendor implied curve (level medians)",
   x:vendorCurve.map(p=>p.x),y:vendorCurve.map(p=>p.y),
   customdata:vendorCurve.map(p=>[fmt(p.nominal,6),fmt(p.x,6),fmt(p.y,6),fmt(p.count,0),"true",unit].map(esc)),
   line:{color:theme.vendor,width:2,dash:"dash"},marker:{color:theme.vendor,size:7,symbol:"diamond"},
   hovertemplate:"<b>Vendor calibration levels</b><br>Nominal concentration: %{customdata[0]} %{customdata[5]}<br>Median nominal concentration: %{customdata[1]}<br>Median vendor response: %{customdata[2]}<br>Used calibrator replicates: %{customdata[3]}<extra></extra>"});
 }
 let xMin=num(m.range_min),xMax=num(m.range_max);
 const positiveX=valid.map(p=>num(p.regression_concentration)).filter(x=>x!==null&&x>0);
 if(xMin===null)xMin=positiveX.length?Math.min(...positiveX):Math.min(...valid.map(p=>p.regression_concentration));
 if(xMax===null)xMax=valid.length?Math.max(...valid.map(p=>p.regression_concentration)):null;
 const modelName=String(m.model||"").toLowerCase();
 if((modelName==="wagner"||modelName==="power")&&xMin<=0)xMin=positiveX.length?Math.min(...positiveX):null;
 if(xMin!==null&&xMax!==null&&xMax>=xMin&&String(m.fit_status||"").toLowerCase()==="ok"){
  const xValues=Array.from({length:121},(_,i)=>xMin+(xMax-xMin)*i/120);
  const yValues=xValues.map(x=>predictCalibrationResponse(m,x));
  const linePoints=xValues.map((x,i)=>({x,y:yValues[i]})).filter(p=>p.y!==null);
  if(linePoints.length>1){
   const detail=[m.model||"—",m.weighting||"none",m.intercept_mode||"—",fmt(m.coefficient_0,8),fmt(m.coefficient_1,8),
    fmt(m.coefficient_2,8),fmt(m.coefficient_3,8),fmt(m.r_squared,8),fmt(m.adjusted_r_squared,8),fmt(m.rmse,8),
    fmt(m.n_points,0),m.fit_status||"—",m.calibration_acceptance_status||"—",m.monotonicity_status||"—",
    fmt(m.range_min,6),fmt(m.range_max,6),modelEquation(m)].map(esc);
   traces.push({type:"scatter",mode:"lines",name:String(m.model||"Model")+" fit",x:linePoints.map(p=>p.x),y:linePoints.map(p=>p.y),
    customdata:linePoints.map(()=>detail),line:{color:theme.modelCurve,width:3},
    hovertemplate:"<b>Fitted calibration curve</b><br>Model: %{customdata[0]}<br>Weighting: %{customdata[1]}<br>Intercept mode: %{customdata[2]}<br>"+
     "Concentration: %{x:.6g} "+esc(unit)+"<br>Predicted response: %{y:.6g}<br>Coefficients c₀ / c₁ / c₂ / c₃: %{customdata[3]} / %{customdata[4]} / %{customdata[5]} / %{customdata[6]}<br>"+
     "R² / adjusted R²: %{customdata[7]} / %{customdata[8]}<br>RMSE: %{customdata[9]}<br>Fit points: %{customdata[10]}<br>Fit / acceptance / monotonicity: %{customdata[11]} / %{customdata[12]} / %{customdata[13]}<br>"+
     "Calibration range: %{customdata[14]}–%{customdata[15]} "+esc(unit)+"<br>Equation: %{customdata[16]}<extra></extra>"});
  }
 }
 const layout={autosize:true,paper_bgcolor:theme.modelPanel,plot_bgcolor:theme.modelPanel,font:{color:theme.text,family:"system-ui, sans-serif"},
  margin:{l:78,r:22,t:22,b:145},hovermode:"closest",showlegend:true,legend:{orientation:"h",y:-.5,x:0},
  xaxis:{title:{text:"Concentration ["+unit+"]: Streamfind regression / vendor calculated",standoff:24},gridcolor:theme.grid,zerolinecolor:theme.axis,zeroline:false,automargin:true},
  yaxis:{title:{text:responseName},gridcolor:theme.grid,zeroline:true,zerolinecolor:theme.axis,automargin:true},
  annotations:valid.length?[]:[{text:"No calibration observations are available for this model.",showarrow:false,font:{size:14,color:theme.muted}}]};
 Plotly.react(element,traces,layout,{responsive:true,displaylogo:false,scrollZoom:true});
}
function showCalibrationPlots(){
 requestAnimationFrame(()=>{
  const activeTheme=document.body.dataset.theme||"dark";
  if(!modelPlotsRendered||modelPlotsTheme!==activeTheme){models.forEach((m,index)=>drawCalibrationPlot(m,index));modelPlotsRendered=true;modelPlotsTheme=activeTheme;}
  else models.forEach((m,index)=>Plotly.Plots.resize(document.getElementById("model-plot-"+index)));
 });
}
function setTheme(theme){
 document.body.dataset.theme=theme;
 const light=theme==="light",button=document.getElementById("themeToggle");
 document.getElementById("themeIcon").textContent=light?"☾":"☼";
 document.getElementById("themeLabel").textContent=light?"Dark mode":"Light mode";
 button.setAttribute("aria-pressed",String(light));
 button.setAttribute("aria-label",light?"Switch to dark mode":"Switch to light mode");
 button.title=light?"Switch to dark mode":"Switch to light mode";
 update();
 if(!document.getElementById("modelsView").hidden)showCalibrationPlots();
}
function init(){
 const select=document.getElementById("compound"),ids=[...new Set(rows.map(r=>r.target_id).filter(Boolean))].sort();
 for(const id of ids){const option=document.createElement("option");option.value=id;option.textContent=(rows.find(r=>r.target_id===id)||{}).compound||id;select.appendChild(option);}
 renderModels();update();
}
document.querySelectorAll(".tabs button").forEach(button=>button.addEventListener("click",()=>{document.querySelectorAll(".tabs button").forEach(b=>b.classList.remove("active"));button.classList.add("active");category=button.dataset.category;update();}));
document.querySelectorAll(".dashboard-tabs button[data-view]").forEach(button=>button.addEventListener("click",()=>{
 document.querySelectorAll(".dashboard-tabs button").forEach(item=>item.classList.toggle("active",item===button));
 document.querySelectorAll(".dashboard-view").forEach(view=>view.hidden=view.id!==button.dataset.view+"View");
 if(button.dataset.view==="comparison")requestAnimationFrame(()=>{
  Plotly.Plots.resize(document.getElementById("chart"));
  Plotly.Plots.resize(document.getElementById("errorChart"));
 });
 else showCalibrationPlots();
}));
document.getElementById("themeToggle").addEventListener("click",()=>setTheme(document.body.dataset.theme==="light"?"dark":"light"));
document.getElementById("relativeMode").addEventListener("click",()=>{const metric=document.getElementById("metric").value;if(metric!=="rt"){barModes[metric]="relative";update();}});
document.getElementById("absoluteMode").addEventListener("click",()=>{barModes[document.getElementById("metric").value]="absolute";update();});
["compound","metric","search","matchedOnly","qualityOnly","includeBelowLimit"].forEach(id=>document.getElementById(id).addEventListener(id==="search"?"input":"change",update));
init();
</script></body></html>
"""


def finite_number(value: Any) -> float | None:
    if value is None or value == "":
        return None
    try:
        number = float(str(value).replace(",", ""))
    except (TypeError, ValueError):
        return None
    return number if math.isfinite(number) else None


def truth_value(value: Any) -> bool | None:
    if value is None or value == "":
        return None
    value = str(value).strip().casefold()
    if value in {"true", "yes", "1", "used", "pass"}:
        return True
    if value in {"false", "no", "0", "not used", "fail"}:
        return False
    return None


def normalize_name(value: Any) -> str:
    return re.sub(r"[^a-z0-9]+", "", str(value or "").casefold())


def normalize_label(value: Any) -> str:
    """Normalize case and spacing while preserving decimal/replicate markers."""
    return re.sub(r"\s+", " ", str(value or "").strip().casefold())


def branch_from_text(value: Any) -> str | None:
    text = str(value or "").casefold()
    if re.search(r"(^|[^a-z])mm([^a-z]|$)", text):
        return "MM"
    if re.search(r"(^|[^a-z])cp([^a-z]|$)", text):
        return "CP"
    return None


def sample_category(sample_type: str) -> str:
    value = sample_type.casefold()
    if "blank" in value:
        return "blank"
    if "standard" in value or "calibrat" in value:
        return "calibration"
    if "quality control" in value or value.strip() == "qc" or value.startswith("qc "):
        return "qc"
    return "samples"


def cli_json(cli: Path, arguments: list[str]) -> Any:
    result = subprocess.run(
        [str(cli), *arguments],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        timeout=120,
    )
    if result.returncode:
        raise RuntimeError(
            f"Streamfind CLI failed ({result.returncode}):\n"
            f"{result.stderr.strip() or result.stdout.strip()}"
        )
    output = result.stdout.strip()
    if not output:
        return []
    try:
        return json.loads(output)
    except json.JSONDecodeError as error:
        starts = [position for position in (output.find("["), output.find("{")) if position >= 0]
        if not starts:
            raise RuntimeError(f"CLI did not return JSON: {output[:500]}") from error
        return json.loads(output[min(starts) :])


def descriptor_rows(
    cli: Path,
    project: Path,
    descriptor: dict[str, Any],
    selected_columns: list[str],
    scratch: Path,
) -> list[dict[str, Any]]:
    available = {
        column.get("name")
        for column in descriptor.get("columns", [])
        if isinstance(column, dict)
    }
    columns = [name for name in selected_columns if name in available]
    if not columns or not descriptor.get("row_count"):
        return []
    scratch.mkdir(parents=True, exist_ok=True)
    columns_file = scratch / (
        re.sub(r"[^A-Za-z0-9_-]+", "_", descriptor["result_id"]) + "-columns.json"
    )
    columns_file.write_text(json.dumps(columns), encoding="utf-8")
    rows: list[dict[str, Any]] = []
    offset, page_size = 0, 500
    while True:
        response = cli_json(
            cli,
            [
                "result", "get", "--project-path", str(project),
                "--result-id", descriptor["result_id"], "--include-data",
                "--columns-file", str(columns_file), "--limit", str(page_size),
                "--offset", str(offset),
            ],
        )
        entries = response if isinstance(response, list) else [response]
        if not entries:
            break
        page = entries[0]
        page_rows = page.get("data", []) if isinstance(page, dict) else []
        rows.extend(page_rows)
        if not page.get("has_more") or not page_rows:
            break
        offset += len(page_rows)
    return rows


def read_vendor(path: Path, branch: str, rt_unit: str) -> list[dict[str, Any]]:
    if not path.is_file():
        raise FileNotFoundError(f"Vendor TXT not found: {path}")
    records: list[dict[str, Any]] = []
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream, delimiter="\t")
        if not reader.fieldnames:
            raise ValueError(f"Vendor TXT has no header row: {path}")
        for line_number, source in enumerate(reader, start=2):
            component = str(source.get("Component Name") or "").strip()
            target_id = COMPONENT_TARGETS.get(component)
            if not target_id:
                continue
            sample_type = str(source.get("Sample Type") or "").strip()
            sample_name = str(source.get("Sample Name") or "").strip()
            vendor_rt = finite_number(source.get("Retention Time"))
            if vendor_rt is not None and rt_unit == "minutes":
                vendor_rt *= 60.0
            acceptance_fields = [
                f"{label}: {str(source[label]).strip()}"
                for label in ("Accuracy Acceptance", "Concentration Acceptance")
                if source.get(label)
            ]
            records.append(
                {
                    "row_id": f"{branch}-{line_number}",
                    "branch": branch,
                    "component": component,
                    "target_id": target_id,
                    "compound": target_id.replace("_", " ").title(),
                    "category": sample_category(sample_type),
                    "sample_type": sample_type,
                    "sample_name": sample_name,
                    "vendor_index": str(source.get("Index") or line_number - 1),
                    "actual_concentration": finite_number(source.get("Actual Concentration")),
                    "concentration_unit": str(source.get("Conc. Units") or "ng/mL").strip(),
                    "vendor_area": finite_number(source.get("Area")),
                    "vendor_rt_seconds": vendor_rt,
                    "vendor_concentration": finite_number(source.get("Calculated Concentration")),
                    "vendor_accuracy_percent": finite_number(source.get("Accuracy")),
                    "vendor_acceptance": " / ".join(acceptance_fields) or None,
                    "vendor_used": truth_value(source.get("Used")),
                    "vendor_reportable": truth_value(source.get("Reportable")),
                    "project_matched": False,
                    "analysis": None,
                    "project_area": None,
                    "project_rt_seconds": None,
                    "project_rt_start_seconds": None,
                    "project_rt_end_seconds": None,
                    "project_concentration": None,
                    "project_reportable_concentration": None,
                    "project_accuracy_percent": None,
                    "project_qc_status": None,
                    "project_status": None,
                    "project_calibration_level": None,
                    "project_included": None,
                    "project_exclusion_reason": None,
                }
            )
    return records


def get_workflow(cli: Path, project: Path) -> dict[str, Any]:
    result = cli_json(cli, ["workflow", "get", "--project-path", str(project)])
    if isinstance(result, list):
        return result[0] if result else {}
    return result if isinstance(result, dict) else {}


def operation_graph(
    workflow: dict[str, Any],
) -> tuple[dict[int, dict[str, Any]], dict[int, list[int]]]:
    operations = {
        int(item["id"]): item
        for item in workflow.get("operations", [])
        if isinstance(item, dict) and str(item.get("id", "")).isdigit()
    }
    parents: dict[int, list[int]] = defaultdict(list)
    for edge in workflow.get("connections", []):
        if isinstance(edge, dict):
            target, source = edge.get("target_operation"), edge.get("source_operation")
            if isinstance(target, int) and isinstance(source, int):
                parents[target].append(source)
    return operations, parents


def operation_branch(
    operation_id: int,
    operations: dict[int, dict[str, Any]],
    parents: dict[int, list[int]],
    memo: dict[int, str | None],
    active: set[int] | None = None,
) -> str | None:
    if operation_id in memo:
        return memo[operation_id]
    active = active or set()
    if operation_id in active:
        return None
    active.add(operation_id)
    operation = operations.get(operation_id, {})
    if operation.get("operation") == "mass_spec.base.read_mass_spec_files":
        paths = operation.get("parameters", {}).get("source_paths", [])
        branch = branch_from_text(" ".join(map(str, paths)))
        memo[operation_id] = branch
        return branch
    candidates = {
        value
        for parent in parents.get(operation_id, [])
        if (value := operation_branch(parent, operations, parents, memo, active))
    }
    branch = next(iter(candidates)) if len(candidates) == 1 else None
    memo[operation_id] = branch
    return branch


def read_project_results(
    cli: Path, project: Path, scratch: Path
) -> tuple[dict[str, Any], dict[str, dict[str, list[dict[str, Any]]]]]:
    workflow = get_workflow(cli, project)
    operations, parents = operation_graph(workflow)
    branch_cache: dict[int, str | None] = {}
    descriptors = cli_json(cli, ["result", "current", "--project-path", str(project)])
    if not isinstance(descriptors, list):
        descriptors = []
    tables: dict[str, dict[str, list[dict[str, Any]]]] = {
        key: defaultdict(list)
        for key in ("analyses", "calibration", "quantification", "models")
    }
    present_ports: set[str] = set()

    for descriptor in descriptors:
        if not isinstance(descriptor, dict):
            continue
        operation, port = descriptor.get("producer_operation"), descriptor.get("output_port_id")
        try:
            instance = int(descriptor.get("producer_instance"))
        except (TypeError, ValueError):
            continue
        branch = operation_branch(instance, operations, parents, branch_cache)
        if operation == "mass_spec.base.read_mass_spec_files" and port == "analyses_result":
            branch = branch or "?"
            tables["analyses"][branch].extend(
                descriptor_rows(cli, project, descriptor, ANALYSIS_COLUMNS, scratch)
            )
        elif operation == "mass_spec.chromatograms.mrm_calibration" and branch:
            if port == "mrm_calibration_observations_result":
                tables["calibration"][branch].extend(
                    descriptor_rows(cli, project, descriptor, CALIBRATION_COLUMNS, scratch)
                )
                present_ports.add("calibration")
            elif port == "mrm_calibration_models_result":
                tables["models"][branch].extend(
                    descriptor_rows(cli, project, descriptor, MODEL_COLUMNS, scratch)
                )
                present_ports.add("models")
        elif operation == "mass_spec.chromatograms.mrm_quantification" and port == "mrm_quantification_result" and branch:
            tables["quantification"][branch].extend(
                descriptor_rows(cli, project, descriptor, QUANTIFICATION_COLUMNS, scratch)
            )
            present_ports.add("quantification")

    context = {
        "workflow_name": workflow.get("metadata", {}).get("name", ""),
        "workflow_revision": workflow.get("metadata", {}).get("version"),
        "definition_revision": workflow.get("metadata", {}).get("definition_revision"),
        "available_ports": sorted(present_ports),
        "operations": operations,
        "parents": parents,
        "branch_cache": branch_cache,
    }
    return context, {name: dict(value) for name, value in tables.items()}


def project_analysis_candidates(
    branch: str,
    sample_name: str,
    analyses: dict[str, list[dict[str, Any]]],
) -> list[dict[str, Any]]:
    needle = normalize_name(sample_name)
    if not needle:
        return []
    # Analysis names include a workflow/file prefix before the vendor sample
    # name, and duplicate injections may append a ``(2)`` marker. Require the
    # complete sample label at a separator boundary so short labels such as
    # ``0.1`` cannot also match ``10.1``.
    suffix_pattern = re.compile(
        rf"(?:^|[_\s]){re.escape(str(sample_name).strip())}(?:\s*\(\d+\))?$",
        re.IGNORECASE,
    )
    candidates = [
        row
        for row in analyses.get(branch, [])
        if suffix_pattern.search(str(row.get("analysis") or ""))
    ]
    return sorted(
        candidates,
        key=lambda row: (
            finite_number(row.get("analysis_index"))
            if finite_number(row.get("analysis_index")) is not None
            else math.inf,
            str(row.get("analysis") or ""),
        ),
    )


def result_index(
    rows_by_branch: dict[str, list[dict[str, Any]]],
    branch: str,
) -> dict[tuple[str, str], list[dict[str, Any]]]:
    result: dict[tuple[str, str], list[dict[str, Any]]] = defaultdict(list)
    for row in rows_by_branch.get(branch, []):
        target = normalize_name(row.get("target_id"))
        analysis = normalize_label(row.get("analysis"))
        if target and analysis:
            result[(target, analysis)].append(row)
    return result


def percent_difference(project: float | None, vendor: float | None) -> float | None:
    if project is None or vendor is None or vendor == 0:
        return None
    return (project - vendor) / abs(vendor) * 100.0


def is_peak_not_found(status: Any) -> bool:
    return bool(re.search(r"peak[\s_-]*not[\s_-]*found", str(status or ""), re.IGNORECASE))


def build_dashboard_data(
    vendor_records: list[dict[str, Any]],
    tables: dict[str, dict[str, list[dict[str, Any]]]],
) -> dict[str, Any]:
    analyses = tables["analyses"]
    calibration_rows, quant_rows = tables["calibration"], tables["quantification"]
    models = tables["models"]

    cal_indexes = {
        branch: result_index(calibration_rows, branch)
        for branch in set(calibration_rows) | {"MM", "CP"}
    }
    quant_indexes = {
        branch: result_index(quant_rows, branch)
        for branch in set(quant_rows) | {"MM", "CP"}
    }
    occurrence: dict[tuple[str, str, str], int] = defaultdict(int)

    for record in vendor_records:
        branch, target = record["branch"], record["target_id"]
        group = (branch, normalize_name(target), normalize_label(record["sample_name"]))
        ordinal = occurrence[group]
        occurrence[group] += 1
        analysis_candidates = project_analysis_candidates(branch, record["sample_name"], analyses)
        analysis_row = (
            analysis_candidates[ordinal]
            if ordinal < len(analysis_candidates)
            else None
        )
        analysis = str(analysis_row.get("analysis")) if analysis_row else None
        record["analysis"] = analysis

        selected_index = cal_indexes.get(branch, {}) if record["category"] == "calibration" else quant_indexes.get(branch, {})
        project_candidates = (
            selected_index.get((normalize_name(target), normalize_label(analysis)), [])
            if analysis
            else []
        )
        project_row = project_candidates[0] if project_candidates else None
        project_area = finite_number(project_row.get("peak_area")) if project_row else None
        project_rt = finite_number(project_row.get("peak_rt")) if project_row else None

        if project_row:
            if record["category"] == "calibration":
                record["project_quality_status"] = project_row.get("quality_status")
                record["project_quality_flags"] = project_row.get("quality_flags")
                record["project_concentration"] = finite_number(
                    project_row.get("back_calculated_concentration")
                )
                if project_row.get("included") is True:
                    record["project_reportable_concentration"] = record["project_concentration"]
                record["project_status"] = project_row.get("calibration_level_status")
                record["project_included"] = project_row.get("included")
                record["project_exclusion_reason"] = project_row.get("exclusion_reason")
                record["project_calibration_level"] = project_row.get("calibration_level")
            else:
                record["project_concentration"] = finite_number(
                    project_row.get("final_concentration")
                )
                if record["project_concentration"] is None:
                    record["project_concentration"] = finite_number(
                        project_row.get("calculated_concentration")
                    )
                record["project_status"] = project_row.get("status")
                record["project_qc_status"] = project_row.get("qc_status")
                record["project_quality_status"] = project_row.get("quality_status")
                record["project_quality_flags"] = project_row.get("quality_flags")
                record["project_quantifier_snr"] = project_row.get("quantifier_snr")
                record["project_rt_error_seconds"] = project_row.get("rt_error")
                record["project_reportable_concentration"] = (
                    finite_number(project_row.get("final_concentration"))
                    if project_row.get("quality_status") == "pass"
                    and project_row.get("qualifier_status") == "pass"
                    and project_row.get("calibration_range_status") == "in_range"
                    and project_row.get("sample_type") != "blank"
                    and (project_row.get("sample_type") != "qc" or project_row.get("qc_status") == "pass")
                    else None
                )
                record["project_accuracy_percent"] = finite_number(
                    project_row.get("accuracy_percent")
                )
                if is_peak_not_found(record["project_status"]):
                    project_area = None
                    project_rt = None
                    record["project_concentration"] = None
                    record["project_accuracy_percent"] = None

        record["project_area"] = project_area
        record["project_rt_seconds"] = project_rt
        record["project_matched"] = bool(project_row)
        record["area_difference_percent"] = percent_difference(
            project_area, record["vendor_area"]
        )
        record["rt_difference_seconds"] = (
            project_rt - record["vendor_rt_seconds"]
            if project_rt is not None and record["vendor_rt_seconds"] is not None
            else None
        )
        record["concentration_difference_percent"] = percent_difference(
            record["project_concentration"], record["vendor_concentration"]
        )
        if not record["project_status"] and not project_row:
            record["project_status"] = "No matching MRM result row"

    calibration_points: list[dict[str, Any]] = []
    for branch, branch_points in calibration_rows.items():
        for point in branch_points:
            normalization = str(point.get("normalization") or "none")
            regression_concentration = finite_number(point.get("regression_concentration"))
            response = finite_number(
                point.get("response_ratio")
                if normalization == "internal_standard"
                else point.get("response")
            )
            if regression_concentration is None or response is None:
                continue
            calibration_points.append(
                {
                    "branch": branch,
                    "target_id": point.get("target_id"),
                    "analysis": point.get("analysis"),
                    "normalization": normalization,
                    "internal_standard_id": point.get("internal_standard_id"),
                    "peak_id": point.get("peak_id"),
                    "peak_rt": finite_number(point.get("peak_rt")),
                    "peak_rt_start": finite_number(point.get("peak_rt_start")),
                    "peak_rt_end": finite_number(point.get("peak_rt_end")),
                    "peak_area": finite_number(point.get("peak_area")),
                    "peak_height": finite_number(point.get("peak_height")),
                    "calibration_level": point.get("calibration_level"),
                    "nominal_concentration": finite_number(point.get("nominal_concentration")),
                    "regression_concentration": regression_concentration,
                    "concentration_unit": point.get("concentration_unit"),
                    "response": finite_number(point.get("response")),
                    "internal_standard_response": finite_number(
                        point.get("internal_standard_response")
                    ),
                    "internal_standard_concentration": finite_number(
                        point.get("internal_standard_concentration")
                    ),
                    "response_ratio": finite_number(point.get("response_ratio")),
                    "model_response": response,
                    "included": point.get("included"),
                    "back_calculated_concentration": finite_number(
                        point.get("back_calculated_concentration")
                    ),
                    "residual": finite_number(point.get("residual")),
                    "relative_residual": finite_number(point.get("relative_residual")),
                    "exclusion_reason": point.get("exclusion_reason"),
                    "calibration_level_status": point.get("calibration_level_status"),
                }
            )

    model_summaries: list[dict[str, Any]] = []
    for branch, branch_models in models.items():
        units = {
            str(row.get("target_id")): str(row.get("concentration_unit"))
            for row in calibration_rows.get(branch, [])
            if row.get("target_id") and row.get("concentration_unit")
        }
        normalizations = {
            str(row.get("target_id")): str(row.get("normalization") or "none")
            for row in calibration_rows.get(branch, [])
            if row.get("target_id")
        }
        for model in branch_models:
            target = str(model.get("target_id") or "")
            model_summaries.append(
                {
                    **model,
                    "branch": branch,
                    "compound": target.replace("_", " ").title(),
                    "concentration_unit": units.get(target, "ng/mL"),
                    "normalization": normalizations.get(target, "none"),
                }
            )
    model_summaries.sort(key=lambda item: (item["branch"], item.get("target_id", "")))

    return {
        "rows": vendor_records,
        "models": model_summaries,
        "calibration_points": calibration_points,
    }


def write_dashboard(
    output: Path, dashboard: dict[str, Any], plotly_js_path: Path
) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    data = json.dumps(
        dashboard, ensure_ascii=False, separators=(",", ":"), allow_nan=False
    ).replace("</", r"<\/")
    plotly_js = plotly_js_path.read_text(encoding="utf-8")
    plotly_js = re.sub(
        r"</script", lambda _: r"<\/script", plotly_js, flags=re.IGNORECASE
    )
    html = HTML_TEMPLATE.replace("__PLOTLY_JS__", plotly_js).replace("__DATA__", data)
    output.write_text(html, encoding="utf-8")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=DEFAULT_PROJECT)
    parser.add_argument("--cli", type=Path, default=DEFAULT_CLI)
    parser.add_argument("--mm-txt", type=Path, default=DEFAULT_MM_TXT)
    parser.add_argument("--cp-txt", type=Path, default=DEFAULT_CP_TXT)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument(
        "--plotly-js",
        type=Path,
        default=DEFAULT_PLOTLY_JS,
        help="Local Plotly.js bundle to embed in the standalone HTML.",
    )
    parser.add_argument(
        "--vendor-rt-unit",
        choices=("minutes", "seconds"),
        default="minutes",
        help="Retention-time unit in the vendor TXT reports (default: minutes).",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    project, cli = args.project.expanduser().resolve(), args.cli.expanduser().resolve()
    plotly_js = args.plotly_js.expanduser().resolve()
    if not project.exists():
        raise FileNotFoundError(f"Project not found: {project}")
    if not cli.is_file():
        raise FileNotFoundError(f"Packaged Streamfind CLI not found: {cli}")
    if not plotly_js.is_file():
        raise FileNotFoundError(
            f"Plotly.js bundle not found: {plotly_js}. Install frontend dependencies "
            "or pass --plotly-js with a local Plotly distribution."
        )

    vendor_records = [
        *read_vendor(args.mm_txt.expanduser().resolve(), "MM", args.vendor_rt_unit),
        *read_vendor(args.cp_txt.expanduser().resolve(), "CP", args.vendor_rt_unit),
    ]
    if not vendor_records:
        raise RuntimeError("The vendor TXT files contained no recognized MRM rows.")

    scratch = ROOT / "tmp" / "scratch" / "mrm-dashboard-cli"
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="compare-", dir=scratch) as temporary:
        context, tables = read_project_results(cli, project, Path(temporary))
    dashboard = build_dashboard_data(vendor_records, tables)
    output = args.output.expanduser().resolve()
    write_dashboard(output, dashboard, plotly_js)

    matched = sum(bool(row["project_matched"]) for row in vendor_records)
    paired = sum(
        row["vendor_concentration"] is not None
        and row["project_concentration"] is not None
        for row in vendor_records
    )
    print(f"Dashboard: {output}")
    print(f"Vendor rows: {len(vendor_records)}")
    print(f"Vendor rows with matching MRM result rows: {matched}")
    print(f"Vendor/project concentration pairs: {paired}")
    print(f"Published result categories: {', '.join(context['available_ports']) or 'none'}")
    print("Project database and workflow were read only.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"ERROR: {error}", file=sys.stderr)
        raise SystemExit(1)
