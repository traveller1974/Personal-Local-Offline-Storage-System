using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class ProductPhotoTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "lsm-photo-test-" + Guid.NewGuid().ToString("N"));

    // 最小合法 JPG / PNG 文件头 + 结尾字节，仅用于测试，不依赖外部图片文件
    private static readonly byte[] MinimalJpgA = [0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0xFF, 0xD9];
    private static readonly byte[] MinimalJpgB = [0xFF, 0xD8, 0xFF, 0xE1, 0x00, 0x12, 0x45, 0x78, 0x69, 0x66, 0x00, 0x00, 0x11, 0x22, 0xFF, 0xD9];
    private static readonly byte[] MinimalPng = [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52];

    public ProductPhotoTests() => Directory.CreateDirectory(root);

    public void Dispose()
    {
        try { Directory.Delete(root, true); } catch { }
    }

    private string WriteSampleFile(string name, byte[] bytes)
    {
        var path = Path.Combine(root, name);
        File.WriteAllBytes(path, bytes);
        return path;
    }

    [Fact]
    public void SameModelDifferentColorsKeepIndependentPhotosWithoutMixing()
    {
        var service = new StockService(Path.Combine(root, "data"));
        var redId = service.PurchaseNewProduct(ProductType.Vehicle, "小龟王", "48V20Ah", "红色", "C001", 3, "k1");
        var blueId = service.PurchaseNewProduct(ProductType.Vehicle, "小龟王", "48V20Ah", "蓝色", "C002", 2, "k2");

        var redSrc = WriteSampleFile("red.jpg", MinimalJpgA);
        var blueSrc = WriteSampleFile("blue.png", MinimalPng);

        service.SetProductPhoto(redId, redSrc);
        service.SetProductPhoto(blueId, blueSrc);

        var red = service.GetProduct(redId);
        var blue = service.GetProduct(blueId);

        Assert.NotNull(red.PhotoPath);
        Assert.NotNull(blue.PhotoPath);
        Assert.NotEqual(red.PhotoPath, blue.PhotoPath);
        Assert.Contains($"product-{redId}-", red.PhotoPath);
        Assert.Contains($"product-{blueId}-", blue.PhotoPath);

        var redCheck = ProductPhotoInfo.Inspect(service, red.PhotoPath);
        var blueCheck = ProductPhotoInfo.Inspect(service, blue.PhotoPath);
        Assert.Equal(ProductPhotoStatus.Ready, redCheck.Status);
        Assert.Equal(ProductPhotoStatus.Ready, blueCheck.Status);
        Assert.Equal(MinimalJpgA, ProductPhotoInfo.ReadAllBytesNonLocking(redCheck.FullPath!));
        Assert.Equal(MinimalPng, ProductPhotoInfo.ReadAllBytesNonLocking(blueCheck.FullPath!));

        // 更换红色车的照片，绝不影响蓝色车的照片
        var redSrc2 = WriteSampleFile("red2.jpg", MinimalJpgB);
        service.SetProductPhoto(redId, redSrc2);

        var redAfter = service.GetProduct(redId);
        var blueAfter = service.GetProduct(blueId);
        Assert.NotEqual(red.PhotoPath, redAfter.PhotoPath);
        Assert.Equal(blue.PhotoPath, blueAfter.PhotoPath);
        Assert.Equal(MinimalJpgB, ProductPhotoInfo.ReadAllBytesNonLocking(service.AttachmentPath(redAfter.PhotoPath!)));
        Assert.Equal(MinimalPng, ProductPhotoInfo.ReadAllBytesNonLocking(service.AttachmentPath(blueAfter.PhotoPath!)));
    }

    [Fact]
    public void InspectHandlesNoneMissingCorruptedAndInvalidPathsGracefully()
    {
        var service = new StockService(Path.Combine(root, "data"));
        var id = service.PurchaseNewProduct(ProductType.Vehicle, "冠能", "60V20Ah", "白色", "", 1, "k1");

        // 1. 无照片
        var none = ProductPhotoInfo.Inspect(service, null);
        Assert.Equal(ProductPhotoStatus.None, none.Status);
        Assert.Equal("暂无照片", none.ShortLabel);
        Assert.False(none.IsProblem);

        // 2. 路径越界/非法
        var invalid = ProductPhotoInfo.Inspect(service, "../secret.jpg");
        Assert.Equal(ProductPhotoStatus.InvalidPath, invalid.Status);
        Assert.True(invalid.IsProblem);

        // 3. 文件缺失
        var src = WriteSampleFile("ok.jpg", MinimalJpgA);
        service.SetProductPhoto(id, src);
        var product = service.GetProduct(id);
        var storedFullPath = service.AttachmentPath(product.PhotoPath!);
        File.Delete(storedFullPath);

        var missing = ProductPhotoInfo.Inspect(service, product.PhotoPath);
        Assert.Equal(ProductPhotoStatus.Missing, missing.Status);
        Assert.Equal("照片不见了", missing.ShortLabel);
        Assert.True(missing.IsProblem);

        // 4. 文件损坏（非合法图片头）
        File.WriteAllText(storedFullPath, "not a real jpeg file");
        var corrupted = ProductPhotoInfo.Inspect(service, product.PhotoPath);
        Assert.Equal(ProductPhotoStatus.Corrupted, corrupted.Status);
        Assert.Equal("照片打不开", corrupted.ShortLabel);
        Assert.True(corrupted.IsProblem);

        // 5. 空文件
        File.WriteAllBytes(storedFullPath, []);
        var empty = ProductPhotoInfo.Inspect(service, product.PhotoPath);
        Assert.Equal(ProductPhotoStatus.Corrupted, empty.Status);
    }

    [Fact]
    public void NonLockingReadAllowsImmediateReplaceCleanupBackupAndRestore()
    {
        var dataDir = Path.Combine(root, "data");
        var service = new StockService(dataDir);
        var id1 = service.PurchaseNewProduct(ProductType.Vehicle, "雅迪", "72V20Ah", "黑色", "", 4, "k1");
        var accId = service.CreateAccessory("后视镜", "左右一对", "雅迪", 5, 0, photoSource: WriteSampleFile("acc.png", MinimalPng), key: "k2");

        var firstPhoto = WriteSampleFile("v1.jpg", MinimalJpgA);
        service.SetProductPhoto(id1, firstPhoto);
        var oldRelative = service.GetProduct(id1).PhotoPath!;
        var oldFull = service.AttachmentPath(oldRelative);

        // 读取并校验后文件不被锁定
        var check1 = ProductPhotoInfo.Inspect(service, oldRelative);
        Assert.True(check1.IsReady);
        var bytes = ProductPhotoInfo.ReadAllBytesNonLocking(oldFull);
        Assert.Equal(MinimalJpgA, bytes);

        // 立即换照片并清理旧图，验证旧图无占用、可正常清理
        var secondPhoto = WriteSampleFile("v2.jpg", MinimalJpgB);
        service.SetProductPhoto(id1, secondPhoto);
        var newRelative = service.GetProduct(id1).PhotoPath!;
        var newFull = service.AttachmentPath(newRelative);

        // 读取新图后直接备份与清理
        Assert.True(ProductPhotoInfo.Inspect(service, newRelative).IsReady);
        _ = ProductPhotoInfo.ReadAllBytesNonLocking(newFull);

        service.Maintain();
        Assert.False(File.Exists(oldFull));
        Assert.True(File.Exists(newFull));

        var backupDir = Path.Combine(root, "backup");
        service.Backup(backupDir);

        var restoredDir = Path.Combine(root, "restored");
        var restoredService = new StockService(restoredDir);
        restoredService.Restore(backupDir);

        var restoredVehicle = restoredService.GetProduct(id1);
        var restoredAcc = restoredService.GetProduct(accId);
        Assert.Equal(newRelative, restoredVehicle.PhotoPath);
        Assert.True(ProductPhotoInfo.Inspect(restoredService, restoredVehicle.PhotoPath).IsReady);
        Assert.True(ProductPhotoInfo.Inspect(restoredService, restoredAcc.PhotoPath).IsReady);
        Assert.Equal(MinimalJpgB, ProductPhotoInfo.ReadAllBytesNonLocking(restoredService.AttachmentPath(restoredVehicle.PhotoPath!)));
        Assert.Equal(MinimalPng, ProductPhotoInfo.ReadAllBytesNonLocking(restoredService.AttachmentPath(restoredAcc.PhotoPath!)));
    }
}
