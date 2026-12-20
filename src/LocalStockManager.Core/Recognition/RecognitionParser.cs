using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;
namespace LocalStockManager.Core.Recognition;
public static class RecognitionParser
{
    public static RecognitionResult Parse(string text)
    {
        text=text.Trim();
        if(text.StartsWith("```",StringComparison.Ordinal))
        {
            var newline=text.IndexOf('\n');
            if(newline<0||!text.EndsWith("```",StringComparison.Ordinal))throw Error("$","返回内容不完整");
            var language=text[3..newline].Trim();
            if(language.Length>0&&!language.Equals("json",StringComparison.OrdinalIgnoreCase))throw Error("$","返回内容格式不对");
            text=text[(newline+1)..^3].Trim();
        }
        try
        {
            using var doc=JsonDocument.Parse(text,new JsonDocumentOptions{MaxDepth=16});var root=doc.RootElement;
            CheckDuplicates(root,"$");
            var warnings=new List<string>();
            Object(root,"$",warnings,"actualQuantityColumn","rows","sectionTotals","warnings");
            var actual=ActualColumn(root,warnings);
            if(!root.TryGetProperty("rows",out var rowArray))throw Error("rows","字段缺失");
            if(rowArray.ValueKind!=JsonValueKind.Array)throw Error("rows","必须为明细数组");
            if(rowArray.GetArrayLength() is 0 or >1000)throw Error("rows","明细数量必须为1至1000行");
            var rows=new List<RecognizedRow>();var rowIndex=0;
            foreach(var row in rowArray.EnumerateArray())
            {
                var path=$"rows[{rowIndex++}]";var issues=new List<string>();
                Object(row,path,issues,"originalOrder","rawName","name","materialCode","spec","color","type","sectionEvidence","rawQuantity","rawUnit","marker","issues","quantityColumn","quantityCandidates");
                issues.AddRange(Strings(row,"issues",path+".issues"));
                string S(string key,bool scalar=false)
                {
                    if(!row.TryGetProperty(key,out var e)||e.ValueKind==JsonValueKind.Null){issues.Add($"{key} 缺失，请人工核对");return "";}
                    var value=e.ValueKind==JsonValueKind.String?e.GetString()!:
                        scalar&&e.ValueKind is JsonValueKind.Number or JsonValueKind.True or JsonValueKind.False?e.GetRawText():
                        throw Error(path+"."+key,"字段类型无效，必须为文字");
                    if(value.Length>2000)throw Error(path+"."+key,"字段超过2000字符");
                    return value;
                }
                var typeText=S("type");
                if(!Enum.TryParse<RecognitionProductType>(typeText,false,out var type)||!Enum.IsDefined(type)||typeText!=type.ToString())
                {type=RecognitionProductType.Unknown;issues.Add("货物类型不明，请人工确认");}
                var raw=S("rawQuantity",true).Trim();
                var name=S("name");var original=S("rawName");var code=S("materialCode");
                var suffix=Regex.Match(original,@"^(?<name>.+)[（(](?<code>[0-9]+)[）)]\s*$",RegexOptions.Singleline);
                if(suffix.Success)
                {if(code.Length>0&&code!=suffix.Groups["code"].Value)issues.Add("物料编码与名称括号不一致");code=suffix.Groups["code"].Value;name=suffix.Groups["name"].Value.Trim();}
                name=Regex.Replace(name,@"\s*[\r\n]+\s*"," ").Trim();
                var color=S("color");var unit=S("rawUnit").Trim();var evidence=S("sectionEvidence");
                if(type is RecognitionProductType.Battery or RecognitionProductType.Charger && color.Length>0)issues.Add("无颜色类型出现颜色文字，请核对列错位并人工修正");
                var unitOk=type switch
                {
                    RecognitionProductType.Vehicle=>unit is "PC" or "辆" or "台",
                    RecognitionProductType.Battery=>unit is "PAA" or "组" or "套" or "块",
                    RecognitionProductType.Charger=>unit is "PC" or "个" or "件" or "台",
                    RecognitionProductType.Accessory=>unit is "Z1" or "件" or "个" or "套" or "付" or "副" or "条" or "对" or "只" or "支" or "把" or "盒" or "包",
                    _=>false
                };
                if(!unitOk||type==RecognitionProductType.Unknown)issues.Add("类型与原单位冲突或未知，必须人工确认");
                if(type==RecognitionProductType.Vehicle&&name.Contains("充电")||type==RecognitionProductType.Charger&&name.Contains("电池")||type==RecognitionProductType.Battery&&name.Contains("充电"))issues.Add("名称与类型冲突");
                var sectionTypes=new[]{(Label:"成车",Type:RecognitionProductType.Vehicle),(Label:"电池",Type:RecognitionProductType.Battery),(Label:"充电器",Type:RecognitionProductType.Charger),(Label:"附件",Type:RecognitionProductType.Accessory)}.Where(s=>evidence.Contains(s.Label,StringComparison.Ordinal)).Select(s=>s.Type).Distinct().ToList();
                if(sectionTypes.Count>1||sectionTypes.Count==1&&sectionTypes[0]!=type)issues.Add("分区依据与货物类型冲突，必须人工确认");
                if(evidence.Length==0)issues.Add("分区依据缺失，必须核对类型");
                var order=S("originalOrder",true);
                if(row.TryGetProperty("originalOrder",out var orderValue)&&orderValue.ValueKind is not(JsonValueKind.String or JsonValueKind.Null)&&
                   (orderValue.ValueKind!=JsonValueKind.Number||!long.TryParse(order,NumberStyles.None,CultureInfo.InvariantCulture,out _)))
                    throw Error(path+".originalOrder","必须为文字或非负整数序号");
                var candidates = new List<QuantityCandidate>();
                if(row.TryGetProperty("quantityCandidates",out var choices) && choices.ValueKind == JsonValueKind.Array)
                    foreach(var candidate in choices.EnumerateArray().Take(10))
                        if(candidate.ValueKind == JsonValueKind.Object && candidate.TryGetProperty("header",out var h) && h.ValueKind == JsonValueKind.String &&
                           candidate.TryGetProperty("value",out var v) && v.ValueKind is JsonValueKind.String or JsonValueKind.Number)
                            candidates.Add(new(h.GetString()!,v.ValueKind==JsonValueKind.String?v.GetString()!:v.GetRawText()));
                var column = row.TryGetProperty("quantityColumn",out var col) && col.ValueKind == JsonValueKind.String ? col.GetString()! : "";
                (raw,column)=SelectActualQuantity(raw,column,candidates,actual,issues);
                if(!Quantity(raw,out _))issues.Add("实发数量缺失或不是有效的非负整数，请人工修正");
                if(name.Length==0||raw.Length==0)issues.Add("必填名称或实发数量不清楚");
                if(name.Contains("合计")||name.Contains("总计")||name.Contains("小计")||original.Contains("合计")||original.Contains("总计")||original.Contains("小计"))
                {warnings.Add("识别结果里混入了合计行，已去掉，没有当货品入库，请对照照片核对。");continue;}
                rows.Add(new(order,original,name,code,S("spec"),color,type,evidence,raw,unit,S("marker"),issues.Distinct().ToList())
                    { RowId = $"row-{rowIndex:D4}", QuantityColumn = column, QuantityCandidates = candidates });
            }
            var totals=new Dictionary<RecognitionProductType,long?>();
            var hasTotals=root.TryGetProperty("sectionTotals",out var t)&&t.ValueKind!=JsonValueKind.Null;
            if(hasTotals)Object(t,"sectionTotals",warnings,"Vehicle","Battery","Charger","Accessory");
            foreach(var type in new[]{RecognitionProductType.Vehicle,RecognitionProductType.Battery,RecognitionProductType.Charger,RecognitionProductType.Accessory})
            {
                totals[type]=null;
                if(!hasTotals||!t.TryGetProperty(type.ToString(),out var value)||value.ValueKind==JsonValueKind.Null)continue;
                var raw=value.ValueKind==JsonValueKind.String?value.GetString()!:value.ValueKind==JsonValueKind.Number?value.GetRawText():"";
                if(Quantity(raw,out var n))totals[type]=n;
                else warnings.Add($"sectionTotals.{type} 无效，已标记为未知，请人工核对");
            }
            if(!hasTotals)warnings.Add("分区合计未返回，请对照原图人工核对。");
            warnings.AddRange(Strings(root,"warnings","warnings"));
            if(!actual)warnings.Add("没有看清照片中的数量，请填写本次进货数量。加入清单时使用你填写的值。");
            return new(rows,totals,warnings.Distinct().ToList(),actual);
        }
        catch(JsonException){throw Error("$","JSON 无效、嵌套过深或输出截断");}
    }
    public static bool Quantity(string text,out long value)=>long.TryParse(text,NumberStyles.None,CultureInfo.InvariantCulture,out value)&&value is >=0 and <=int.MaxValue;
    private static (string Quantity,string Column) SelectActualQuantity(string raw,string column,
        IReadOnlyList<QuantityCandidate> candidates,bool actual,List<string> issues)
    {
        // Select an explicitly transcribed column, never calculate a missing quantity from a total or another column.
        if(!actual)return (raw,column);
        static string Header(string value)=>Regex.Replace(value,@"\s","");
        static bool IsActual(string value)=>value is "实发" or "实发数量" or "实际发货" or "实际发货数量" or "本次送货" or "本次送货数量";
        var actualCandidates=candidates.Where(c=>IsActual(Header(c.Header))).ToArray();
        if(actualCandidates.Length==0)
        {
            if(Header(column) is "计划" or "计划数量" or "欠发" or "欠发数量")
                issues.Add("识别取了计划或欠发列，请对照照片填写本次进货数量。");
            return (raw,column);
        }
        var values=actualCandidates.Select(c=>c.Value.Trim()).Distinct(StringComparer.Ordinal).ToArray();
        if(values.Length!=1||!Quantity(values[0],out var actualValue))
        {
            issues.Add("识别出的实发数量有矛盾或看不清，请对照照片填写。");
            return (raw,column);
        }
        var planned=candidates.Where(c=>Header(c.Header) is "计划" or "计划数量").Select(c=>c.Value.Trim()).Distinct().ToArray();
        var shortage=candidates.Where(c=>Header(c.Header) is "欠发" or "欠发数量").Select(c=>c.Value.Trim()).Distinct().ToArray();
        if(planned.Length==1&&shortage.Length==1&&Quantity(planned[0],out var plannedValue)&&Quantity(shortage[0],out var shortageValue)&&
            plannedValue!=actualValue+shortageValue)
        {
            issues.Add("照片的计划、实发和欠发数量对不上，请对照照片检查；程序没有按差额改数量。");
            return (raw,column);
        }
        if(raw!=values[0])issues.Add($"识别数量与实发列不同，已按实发列填写{values[0]}，请对照照片检查。");
        return (values[0],actualCandidates[0].Header);
    }
    private static bool ActualColumn(JsonElement root,List<string> warnings)
    {
        if(!root.TryGetProperty("actualQuantityColumn",out var column)||column.ValueKind==JsonValueKind.Null)
        {warnings.Add("actualQuantityColumn 缺失，实发列尚未确认。");return false;}
        if(column.ValueKind is JsonValueKind.True or JsonValueKind.False)return column.GetBoolean();
        if(column.ValueKind==JsonValueKind.String)
        {
            var value=column.GetString()!.Trim();
            if(value.Equals("true",StringComparison.OrdinalIgnoreCase)||value.Equals("false",StringComparison.OrdinalIgnoreCase))
            {
                warnings.Add("实发列标志以文字形式返回，已兼容转换，请对照原图核对。");
                return value.Equals("true",StringComparison.OrdinalIgnoreCase);
            }
        }
        var kind=column.ValueKind switch{JsonValueKind.String=>"文字",JsonValueKind.Number=>"数字",JsonValueKind.Array=>"数组",JsonValueKind.Object=>"对象",_=>"未知"};
        warnings.Add($"actualQuantityColumn 格式异常（返回类型：{kind}），实发列已标记为未确认。");
        return false;
    }
    private static RecognitionException Error(string path,string reason)=>new($"识别结果第{path}处有问题：{reason}。没有加入进货清单，请再点一次或手动填写。");
    private static IReadOnlyList<string> Strings(JsonElement obj,string key,string path)
    {
        if(!obj.TryGetProperty(key,out var array)||array.ValueKind==JsonValueKind.Null)return [];
        if(array.ValueKind!=JsonValueKind.Array)throw Error(path,"必须为文字数组");
        var strings=new List<string>();var index=0;
        foreach(var item in array.EnumerateArray())
        {if(item.ValueKind!=JsonValueKind.String)throw Error($"{path}[{index}]","核对说明必须为文字");var value=item.GetString()!;if(value.Length>2000)throw Error($"{path}[{index}]","核对说明超过2000字符");strings.Add(value);index++;}
        return strings;
    }
    private static void Object(JsonElement obj,string path,List<string> notes,params string[] keys)
    {
        if(obj.ValueKind!=JsonValueKind.Object)throw Error(path,"必须为对象");
        if(obj.EnumerateObject().Any(p=>!keys.Contains(p.Name,StringComparer.Ordinal)))notes.Add($"{path} 含额外字段，已忽略，请人工核对");
    }
    private static void CheckDuplicates(JsonElement element,string path)
    {
        if(element.ValueKind==JsonValueKind.Object)
        {
            var names=new HashSet<string>(StringComparer.Ordinal);
            foreach(var property in element.EnumerateObject())
            {
                if(!names.Add(property.Name))throw Error(path,"存在重复字段");
                // Only fixed schema names enter diagnostics; arbitrary returned text stays private.
                var known=new[]{"rows","actualQuantityColumn","sectionTotals","warnings","originalOrder","rawName","name","materialCode","spec","color","type","sectionEvidence","rawQuantity","rawUnit","marker","issues","Vehicle","Battery","Charger","Accessory"};
                CheckDuplicates(property.Value,path+"."+(known.Contains(property.Name,StringComparer.Ordinal)?property.Name:"额外字段"));
            }
        }
        else if(element.ValueKind==JsonValueKind.Array){var i=0;foreach(var item in element.EnumerateArray())CheckDuplicates(item,$"{path}[{i++}]");}
    }
}
