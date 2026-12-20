using Microsoft.Data.Sqlite;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;

namespace LocalStockManager.Core;

public sealed partial class StockService
{
    // Keep the original IDs and historic snapshots. Never infer identity from old names.
    private void MigrateV2(SqliteConnection cn, bool protect)
    {
        if (protect) ProtectionBackup(cn, "before-v2");
        Run(cn, null, "PRAGMA foreign_keys=OFF");
        try
        {
            using var tx = cn.BeginTransaction();
            Run(cn, tx, """
                CREATE TABLE ProductV2(Id INTEGER PRIMARY KEY AUTOINCREMENT, Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL,
                  NameKey TEXT NOT NULL, SpecKey TEXT NOT NULL, Active INTEGER NOT NULL CHECK(Active IN(0,1)),
                  Type TEXT NOT NULL DEFAULT 'Unknown', Color TEXT, MaterialCode TEXT, Complete INTEGER NOT NULL DEFAULT 0 CHECK(Complete IN(0,1)),
                  ColorKey TEXT NOT NULL DEFAULT '', CodeKey TEXT NOT NULL DEFAULT '', LastUsed TEXT NOT NULL);
                INSERT INTO ProductV2(Id,Name,Spec,Unit,NameKey,SpecKey,Active,LastUsed)
                  SELECT Id,Name,Spec,Unit,NameKey,SpecKey,Active,$today FROM Product;
                DROP TABLE Product;
                ALTER TABLE ProductV2 RENAME TO Product;
                CREATE UNIQUE INDEX UX_Product_Identity ON Product(Type,NameKey,SpecKey,ColorKey,CodeKey) WHERE Complete=1;
                CREATE UNIQUE INDEX UX_Product_Legacy ON Product(NameKey,SpecKey) WHERE Complete=0;
                ALTER TABLE DocumentLine ADD COLUMN LineOrder INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE DocumentLine ADD COLUMN PhotoOrder INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE DocumentLine ADD COLUMN OriginalOrder TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN Type TEXT NOT NULL DEFAULT 'Unknown';
                ALTER TABLE DocumentLine ADD COLUMN Color TEXT;
                ALTER TABLE DocumentLine ADD COLUMN MaterialCode TEXT;
                ALTER TABLE DocumentLine ADD COLUMN Marker TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN RawUnit TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN RawName TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN ReviewNote TEXT NOT NULL DEFAULT '';
                ALTER TABLE Attachment ADD COLUMN Metadata TEXT NOT NULL DEFAULT '';
                CREATE TEMP TABLE LegacyLineOrder(Id INTEGER PRIMARY KEY, Number INTEGER NOT NULL);
                INSERT INTO LegacyLineOrder SELECT Id,ROW_NUMBER() OVER(PARTITION BY DocumentId ORDER BY Id) FROM DocumentLine;
                UPDATE DocumentLine SET LineOrder=(SELECT Number FROM LegacyLineOrder x WHERE x.Id=DocumentLine.Id);
                DROP TABLE LegacyLineOrder;
                CREATE UNIQUE INDEX UX_Line_Order ON DocumentLine(DocumentId,LineOrder);
                CREATE INDEX IX_Product_Filter ON Product(Type,Name,Spec,Color,MaterialCode);
                CREATE INDEX IX_Line_Filter ON DocumentLine(Type,Name,Spec,Color,MaterialCode,DocumentId);
                CREATE INDEX IX_Document_Query ON Document(BusinessDate,Kind,Status,OccurredAt,Id);
                INSERT OR REPLACE INTO Metadata VALUES('RetentionYears','5');
                PRAGMA user_version=2;
                """, ("$today", Rules.DateText(clock.Today)));
            FaultInjector?.Invoke("BeforeMigrationCommit");
            using(var check=Command(cn,tx,"PRAGMA foreign_key_check")) using(var r=check.ExecuteReader())
                if(r.Read()) throw new BusinessException("迁移关联检查失败，已回滚。");
            tx.Commit();
        }
        finally { Run(cn, null, "PRAGMA foreign_keys=ON"); }
    }

    // v3（初衷功能，有意突破 schema v2 不变）：配件备注/照片/适配车型、缺件参考标记；
    // StockBalance 去掉非负 CHECK，负库存改由 Domain 按类型把关（成车/电池/充电器硬拦，配件警告放行）。
    private void MigrateV3(SqliteConnection cn, bool protect)
    {
        if (protect) ProtectionBackup(cn, "before-v3");
        Run(cn, null, "PRAGMA foreign_keys=OFF");
        try
        {
            using var tx = cn.BeginTransaction();
            Run(cn, tx, """
                ALTER TABLE Product ADD COLUMN Note TEXT NOT NULL DEFAULT '';
                ALTER TABLE Product ADD COLUMN PhotoPath TEXT;
                ALTER TABLE Product ADD COLUMN MissingCount INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE Product ADD COLUMN MissingNote TEXT NOT NULL DEFAULT '';
                ALTER TABLE Product ADD COLUMN FitModels TEXT NOT NULL DEFAULT '';
                CREATE TABLE StockBalanceV3(ProductId INTEGER PRIMARY KEY REFERENCES Product(Id), Warehouse INTEGER NOT NULL, Store INTEGER NOT NULL,
                  CHECK(Warehouse+Store<=2147483647));
                INSERT INTO StockBalanceV3 SELECT ProductId,Warehouse,Store FROM StockBalance;
                DROP TABLE StockBalance;
                ALTER TABLE StockBalanceV3 RENAME TO StockBalance;
                PRAGMA user_version=3;
                """);
            FaultInjector?.Invoke("BeforeMigrationCommit");
            using(var check=Command(cn,tx,"PRAGMA foreign_key_check")) using(var r=check.ExecuteReader())
                if(r.Read()) throw new BusinessException("迁移关联检查失败，已回滚。");
            tx.Commit();
        }
        finally { Run(cn, null, "PRAGMA foreign_keys=ON"); }
    }

    // v4：给货品增加「放在哪」位置备注字段（默认空串，不影响库存计算与旧数据）。
    private void MigrateV4(SqliteConnection cn, bool protect)
    {
        if (protect) ProtectionBackup(cn, "before-v4");
        Run(cn, null, "PRAGMA foreign_keys=OFF");
        try
        {
            using var tx = cn.BeginTransaction();
            Run(cn, tx, """
                ALTER TABLE Product ADD COLUMN Location TEXT NOT NULL DEFAULT '';
                PRAGMA user_version=4;
                """);
            FaultInjector?.Invoke("BeforeMigrationCommit");
            using(var check=Command(cn,tx,"PRAGMA foreign_key_check")) using(var r=check.ExecuteReader())
                if(r.Read()) throw new BusinessException("迁移关联检查失败，已回滚。");
            tx.Commit();
        }
        finally { Run(cn, null, "PRAGMA foreign_keys=ON"); }
    }

    // v5：给货品增加独立「俗名（Alias）」字段（默认空串，可随时修改且不锁账，不影响厂家原单身份）。
    private void MigrateV5(SqliteConnection cn, bool protect)
    {
        if (protect) ProtectionBackup(cn, "before-v5");
        Run(cn, null, "PRAGMA foreign_keys=OFF");
        try
        {
            using var tx = cn.BeginTransaction();
            Run(cn, tx, """
                ALTER TABLE Product ADD COLUMN Alias TEXT NOT NULL DEFAULT '';
                PRAGMA user_version=5;
                """);
            FaultInjector?.Invoke("BeforeMigrationCommit");
            using(var check=Command(cn,tx,"PRAGMA foreign_key_check")) using(var r=check.ExecuteReader())
                if(r.Read()) throw new BusinessException("迁移关联检查失败，已回滚。");
            tx.Commit();
        }
        finally { Run(cn, null, "PRAGMA foreign_keys=ON"); }
    }

    // v6：新增乡镇批发门店档案表 WholesalePartner，并给 Document 增加批发快照字段（PartnerId/TownshipSnapshot/PartnerNameSnapshot）。
    private void MigrateV6(SqliteConnection cn, bool protect)
    {
        if (protect) ProtectionBackup(cn, "before-v6");
        Run(cn, null, "PRAGMA foreign_keys=OFF");
        try
        {
            using var tx = cn.BeginTransaction();
            Run(cn, tx, """
                CREATE TABLE WholesalePartner(
                    Id INTEGER PRIMARY KEY AUTOINCREMENT,
                    Township TEXT NOT NULL,
                    StoreName TEXT NOT NULL DEFAULT '',
                    Contact TEXT NOT NULL DEFAULT '',
                    Note TEXT NOT NULL DEFAULT '',
                    TownshipKey TEXT NOT NULL,
                    StoreNameKey TEXT NOT NULL DEFAULT '',
                    Active INTEGER NOT NULL DEFAULT 1 CHECK(Active IN(0,1)),
                    LastUsed TEXT NOT NULL DEFAULT '',
                    UNIQUE(TownshipKey, StoreNameKey)
                );
                CREATE INDEX IX_Partner_Active ON WholesalePartner(Active, LastUsed, Township, StoreName);
                ALTER TABLE Document ADD COLUMN PartnerId INTEGER NULL REFERENCES WholesalePartner(Id);
                ALTER TABLE Document ADD COLUMN TownshipSnapshot TEXT NOT NULL DEFAULT '';
                ALTER TABLE Document ADD COLUMN PartnerNameSnapshot TEXT NOT NULL DEFAULT '';
                CREATE INDEX IX_Document_Wholesale ON Document(Channel, TownshipSnapshot, BusinessDate, Status);
                PRAGMA user_version=6;
                """);
            FaultInjector?.Invoke("BeforeMigrationCommit");
            using(var check=Command(cn,tx,"PRAGMA foreign_key_check")) using(var r=check.ExecuteReader())
                if(r.Read()) throw new BusinessException("迁移关联检查失败，已回滚。");
            tx.Commit();
        }
        finally { Run(cn, null, "PRAGMA foreign_keys=ON"); }
    }

    private void ProtectionBackup(SqliteConnection source, string label)
    {
        var folder=Path.Combine(Path.GetDirectoryName(DataDirectory)!,"ProtectionBackups"); Directory.CreateDirectory(folder);
        var temp=Path.Combine(folder,"temp-"+Guid.NewGuid().ToString("N")); Directory.CreateDirectory(temp);
        try
        {
            using(var target=new SqliteConnection(new SqliteConnectionStringBuilder{DataSource=Path.Combine(temp,"stock.db"),Pooling=false}.ToString()))
            { target.Open(); source.BackupDatabase(target); }
            var version=Convert.ToInt32(Scalar(source,null,"PRAGMA user_version"));
            var photoSql=version>=3
                ?"SELECT Path FROM Attachment WHERE Path IS NOT NULL AND Path <> '' UNION SELECT PhotoPath FROM Product WHERE PhotoPath IS NOT NULL AND PhotoPath <> ''"
                :"SELECT Path FROM Attachment WHERE Path IS NOT NULL AND Path <> ''";
            using(var cmd=Command(source,null,photoSql)) using(var r=cmd.ExecuteReader())
                while(r.Read())
                {
                    var relative=r.GetString(0);
                    var sourcePath=ManagedPath(relative);
                    if(!File.Exists(sourcePath))continue;
                    var target=Path.Combine(temp,relative);
                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                    File.Copy(sourcePath,target);
                }
            var files=Directory.GetFiles(temp,"*",SearchOption.AllDirectories).ToDictionary(f=>Path.GetRelativePath(temp,f).Replace('\\','/'),Hash);
            File.WriteAllText(Path.Combine(temp,"manifest.json"),JsonSerializer.Serialize(new BackupManifest(version,files)));
            ZipFile.CreateFromDirectory(temp,Path.Combine(folder,$"{clock.Now:yyyyMMdd-HHmmss}-{label}-{Guid.NewGuid():N}.stockbackup"));
        }
        finally { Directory.Delete(temp,true); }
    }

    public void CompleteProduct(long id, ProductType type, string name, string spec, string color, string code, bool active)
    {
        CheckIdentity(type,name,spec,color,code);
        lock(gate)
        {
            using var cn=Connect();using var tx=cn.BeginTransaction();_ = ProductById(cn,tx,id);
            try { Run(cn,tx,"""
                UPDATE Product SET Name=$n,Spec=$s,Unit=$u,NameKey=$nk,SpecKey=$sk,Type=$t,Color=$c,MaterialCode=$m,
                ColorKey=$ck,CodeKey=$mk,Complete=1,Active=$a,LastUsed=$date WHERE Id=$id
                """,("$n",name.Trim()),("$s",spec.Trim()),("$u",Rules.Unit(type)),("$nk",Rules.ExactIdentity(name)),("$sk",Rules.ExactIdentity(spec)),
                ("$t",type.ToString()),("$c",color.Trim()),("$m",code.Trim()),("$ck",Rules.ExactIdentity(color)),("$mk",Rules.ExactIdentity(code)),("$a",active?1:0),("$date",Rules.DateText(clock.Today)),("$id",id)); }
            catch(SqliteException ex) when(ex.SqliteErrorCode==19) { throw new BusinessException("已有货品使用了相同的类型、名称、规格、颜色和编码。请检查资料，库存不会自动合并。"); }
            tx.Commit();
        }
    }
    private static void CheckIdentity(ProductType type,string name,string spec,string color,string code)
    {
        _=Rules.Unit(type);
        if(string.IsNullOrWhiteSpace(name)||name.Length>120||spec.Length>500||color.Length>120||code.Length>120) throw new BusinessException("名称必填；名称、颜色、编码最多120字，规格最多500字。");
        if(type is ProductType.Battery or ProductType.Charger && color.Trim().Length>0) throw new BusinessException("电池和充电器颜色必须为空；请核对原单是否列错位。");
    }
    public long CreateProduct(ProductType type,string name,string spec,string color,string code,long warehouse,long store,string key)
    {
        CheckIdentity(type,name,spec,color,code);Rules.Quantity(warehouse,true);Rules.Quantity(store,true);Rules.Balance(warehouse,store);
        lock(gate)
        {
            using var cn=Connect();using var tx=cn.BeginTransaction();var old=ExistingSubmission(cn,tx,key);
            if(old!=null)return Convert.ToInt64(Scalar(cn,tx,"SELECT ProductId FROM DocumentLine WHERE DocumentId=$id LIMIT 1",("$id",old)));
            try { Run(cn,tx,"""
                INSERT INTO Product(Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed)
                VALUES($n,$s,$u,$nk,$sk,1,$t,$c,$m,1,$ck,$mk,$d)
                """,("$n",name.Trim()),("$s",spec.Trim()),("$u",Rules.Unit(type)),("$nk",Rules.ExactIdentity(name)),("$sk",Rules.ExactIdentity(spec)),
                ("$t",type.ToString()),("$c",color.Trim()),("$m",code.Trim()),("$ck",Rules.ExactIdentity(color)),("$mk",Rules.ExactIdentity(code)),("$d",Rules.DateText(clock.Today))); }
            catch(SqliteException ex) when(ex.SqliteErrorCode==19) { throw new BusinessException("相同资料的货品已存在，请选择已有货品；如果已停用，请先在库存首页启用。"); }
            var id=Convert.ToInt64(Scalar(cn,tx,"SELECT last_insert_rowid()"));
            Run(cn,tx,"INSERT INTO StockBalance VALUES($p,0,0); INSERT INTO CarryForward VALUES($p,0,0)",("$p",id));
            WriteDocument(cn,tx,DocumentKind.Opening,"期初",[new(ProductById(cn,tx,id),warehouse,store)],key);
            tx.Commit();return id;
        }
    }
}
